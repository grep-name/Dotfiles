#include "cheatsheet.hpp"

#include <algorithm>
#include <map>

#include "../services/sys.hpp"

namespace {
constexpr float kPad = 48, kGap = 40, kRowH = 40, kTitleH = 36, kGroupGap = 28, kCols = 3;

std::string keyName(const std::string& k) {
    static const std::map<std::string, std::string> names = {
        {"Return", "Enter"}, {"slash", "/"}, {"Space", "Space"}, {"space", "Space"}, {"Print", "PrtSc"},
        {"Left", "←"}, {"Right", "→"}, {"Up", "↑"}, {"Down", "↓"},
        {"mouse:272", "Left drag"}, {"mouse:273", "Right drag"}, {"mouse_up", "Scroll ↓"}, {"mouse_down", "Scroll ↑"},
        {"XF86AudioRaiseVolume", "Vol +"}, {"XF86AudioLowerVolume", "Vol −"}, {"XF86AudioMute", "Mute"},
        {"XF86AudioMicMute", "Mic mute"}, {"XF86AudioPlay", "Play"}, {"XF86AudioNext", "Next"},
        {"XF86AudioPrev", "Prev"}, {"XF86MonBrightnessUp", "Bright +"}, {"XF86MonBrightnessDown", "Bright −"},
        {"Escape", "Esc"}, {"grave", "`"}, {"Tab", "Tab"}, {"BackSpace", "⌫"}, {"Delete", "Del"},
    };
    if (auto it = names.find(k); it != names.end()) return it->second;
    if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') return std::string(1, char(k[0] - 32));
    return k;
}

std::vector<std::string> mods(int mask) {
    std::vector<std::string> out;
    if (mask & (1 << 6)) out.push_back("Super");
    if (mask & (1 << 2)) out.push_back("Ctrl");
    if (mask & (1 << 0)) out.push_back("Shift");
    if (mask & (1 << 3)) out.push_back("Alt");
    return out;
}

// Several binds that do "the same thing" (Super+1 … Super+0, arrows) fold
// into one combo with a range key.
std::string foldKeys(std::vector<std::string> keys) {
    if (keys.size() == 1) return keys[0];
    const bool digits = std::all_of(keys.begin(), keys.end(), [](auto& k) { return k.size() == 1 && isdigit(k[0]); });
    if (digits) return "1 – 0";
    const bool arrows =
        std::all_of(keys.begin(), keys.end(), [](auto& k) { return k == "←" || k == "→" || k == "↑" || k == "↓"; });
    if (arrows) return "← ↑ → ↓";
    std::string s;
    for (size_t i = 0; i < keys.size(); ++i) s += (i ? " / " : "") + keys[i];
    return s;
}
} // namespace

void Cheatsheet::onOpen() {
    // Re-read every time: the config may have changed since last time.
    sys::run({"hyprctl", "binds"}, [this](std::string out) {
        parse(out);
        loaded_ = true;
        redraw();
    });
}

void Cheatsheet::parse(const std::string& out) {
    struct Bind { int mask; std::string key, desc; };
    std::vector<Bind> binds;
    Bind cur{0, "", ""};
    size_t pos = 0;
    auto flush = [&] {
        if (!cur.desc.empty()) binds.push_back(cur);
        cur = {0, "", ""};
    };
    while (pos < out.size()) {
        size_t end = out.find('\n', pos);
        if (end == std::string::npos) end = out.size();
        std::string line = out.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line[0] == '\t' || line[0] == ' ')) line.erase(0, 1);
        if (line == "bind") flush();
        else if (line.starts_with("modmask: ")) cur.mask = atoi(line.c_str() + 9);
        else if (line.starts_with("key: ")) cur.key = line.substr(5);
        else if (line.starts_with("description: ")) cur.desc = line.substr(13);
    }
    flush();

    groups_.clear();
    // description -> mods -> keys, in config order
    for (const auto& b : binds) {
        const size_t colon = b.desc.find(':');
        std::string cat = colon == std::string::npos ? "Other" : b.desc.substr(0, colon);
        std::string what = colon == std::string::npos ? b.desc : b.desc.substr(colon + 1);
        while (!what.empty() && what[0] == ' ') what.erase(0, 1);
        auto g = std::find_if(groups_.begin(), groups_.end(), [&](auto& x) { return x.name == cat; });
        if (g == groups_.end()) g = groups_.insert(groups_.end(), Group{cat, {}});
        auto r = std::find_if(g->rows.begin(), g->rows.end(), [&](auto& x) { return x.what == what; });
        if (r == g->rows.end()) r = g->rows.insert(g->rows.end(), Row{what, {}});
        // A tap of Super itself shows as just "Super".
        std::vector<std::string> combo = mods(b.mask);
        if (b.key == "SUPER_L" || b.key == "SUPER_R") {
            if (combo.empty()) combo.push_back("Super");
        } else if (b.key == "F23" && b.mask == 65) { // what the Copilot key sends
            combo = {"Copilot"};
        } else {
            combo.push_back(keyName(b.key));
        }
        r->combos.push_back(combo);
    }
    // Fold combos that share the same modifiers.
    for (auto& g : groups_)
        for (auto& r : g.rows) {
            std::vector<std::vector<std::string>> folded;
            std::vector<std::vector<std::string>> keys; // per folded combo
            for (auto& c : r.combos) {
                std::vector<std::string> m(c.begin(), c.end() - 1);
                auto it = std::find_if(folded.begin(), folded.end(),
                                       [&](auto& f) { return std::vector<std::string>(f.begin(), f.end() - 1) == m; });
                if (it == folded.end()) {
                    folded.push_back(c);
                    keys.push_back({c.back()});
                } else {
                    auto& k = keys[size_t(it - folded.begin())];
                    if (std::find(k.begin(), k.end(), c.back()) == k.end()) k.push_back(c.back());
                }
            }
            for (size_t i = 0; i < folded.size(); ++i) folded[i].back() = foldKeys(keys[i]);
            r.combos = folded;
        }
}

float Cheatsheet::groupHeight(const Group& g) const { return kTitleH + g.rows.size() * kRowH + kGroupGap; }

void Cheatsheet::cardSize(float w, float h, float& cw, float& ch) {
    cw = std::min(1500.f, w - 160);
    // Height: the tallest column of the masonry layout.
    std::vector<float> cols(size_t(kCols), 0);
    for (const auto& g : groups_) *std::min_element(cols.begin(), cols.end()) += groupHeight(g);
    const float content = groups_.empty() ? 120 : *std::max_element(cols.begin(), cols.end());
    ch = std::min(h - 120, kPad + 64 + 36 + content + kPad - kGroupGap);
}

void Cheatsheet::paintCard(Painter& p, float x, float y, float w, float h) {
    const auto& th = Theme::get();
    // header: shape badge + title
    const float bs = 52;
    kit::shape(p, x + kPad, y + kPad, bs, kit::kCookie, col(th.primaryContainer));
    text::icon(p, "keyboard", x + kPad + bs / 2, y + kPad + bs / 2, 26, col(th.onPrimaryContainer), 1, 500);
    const TextStyle title{Font::Sans, 34, 700, col(th.onSurface)};
    const TextStyle hint{Font::Sans, 13, 700, col(th.onSurfaceVariant), 3};
    text::drawBaseline(p, "Keyboard shortcuts", x + kPad + bs + 20, y + kPad + bs / 2 + text::capHeight(title) / 2, title);
    const std::string esc = "ESC TO CLOSE";
    text::drawBaseline(p, esc, x + w - kPad - text::width(esc, hint), y + kPad + bs / 2 + text::capHeight(hint) / 2, hint);

    const float top = y + kPad + 64 + 36;
    if (groups_.empty()) {
        const TextStyle sub{Font::Sans, 16, 500, col(th.onSurfaceVariant)};
        text::draw(p, loaded_ ? "No described binds found. Add description = \"Category: label\" to binds in hyprland.lua."
                              : "Loading…",
                   x + kPad, top, sub);
        return;
    }
    const float colW = (w - 2 * kPad - (kCols - 1) * kGap) / kCols;
    std::vector<float> colY(size_t(kCols), top);
    const TextStyle cat{Font::Sans, 13, 800, col(th.primary), 3};
    const TextStyle what{Font::Sans, 16, 500, col(th.onSurface)};
    const TextStyle cap{Font::Sans, 13, 700, col(th.onSurface)};
    const TextStyle plus{Font::Sans, 12, 600, col(th.onSurfaceVariant)};
    p.clip(x, top - 4, w, y + h - kPad / 2 - top + 4);
    for (const auto& g : groups_) {
        const size_t ci = size_t(std::min_element(colY.begin(), colY.end()) - colY.begin());
        const float gx = x + kPad + ci * (colW + kGap);
        float gy = colY[ci];
        text::draw(p, kit::upper(g.name), gx, gy, cat);
        gy += kTitleH;
        for (const auto& r : g.rows) {
            const float cy = gy + kRowH / 2 - 4;
            // keycaps, right aligned; alternatives separated by "or"
            float kx = gx + colW;
            for (int ci2 = int(r.combos.size()) - 1; ci2 >= 0; --ci2) {
                const auto& combo = r.combos[size_t(ci2)];
                for (int k = int(combo.size()) - 1; k >= 0; --k) {
                    const std::string& label = combo[size_t(k)];
                    const float tw = text::width(label, cap);
                    const float kw = std::max(30.f, tw + 18), kh = 28;
                    kx -= kw;
                    // key: a raised cap with a darker lip underneath
                    p.rect(kx, cy - kh / 2 + 2, kw, kh, 8, col(th.surfaceContainerHighest.mix(Color{0, 0, 0, 1}, 0.35f)));
                    p.rect(kx, cy - kh / 2, kw, kh, 8, col(th.surfaceContainerHighest));
                    text::drawBaseline(p, label, kx + kw / 2 - tw / 2, cy + text::capHeight(cap) / 2, cap);
                    kx -= 6;
                }
                if (ci2 > 0) {
                    const float ow = text::width("or", plus);
                    kx -= ow + 4;
                    text::drawBaseline(p, "or", kx, cy + text::capHeight(plus) / 2, plus);
                    kx -= 10;
                }
            }
            text::drawBaseline(p, text::elide(r.what, what, kx - gx - 16), gx, cy + text::capHeight(what) / 2, what);
            gy += kRowH;
        }
        colY[ci] = gy + kGroupGap;
    }
    p.unclip();
}

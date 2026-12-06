#include "panel.hpp"

#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <functional>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "../core/loop.hpp"
#include "../services/dbus.hpp"
#include "../services/hypr.hpp"
#include "../services/sys.hpp"
#include "../services/todo.hpp"
#include "../wl/layer-shell.hpp"

namespace {
LayerConfig panelConfig(Output* o) {
    LayerConfig c;
    c.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
    c.anchor = 15;
    c.exclusive = -1;
    c.keyboard = 1;
    c.ns = "myshell-panel";
    c.output = o;
    return c;
}

std::string fmt(const char* f) {
    char buf[96];
    const time_t t = time(nullptr);
    tm lt;
    localtime_r(&t, &lt);
    strftime(buf, sizeof buf, f, &lt);
    return buf;
}

std::string urlDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            out += char(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

enum Id {
    kDock = 10,       // +index
    kMore = 20,       // +index in sheet
    kMoreButton = 40,
    kPrev, kPlay, kNext,
    kWs = 60,         // +index
    kNote = 80,       // +index
    kResult = 120,    // +index
    kSearch = 200,
    kTodoAdd = 299,
    kTodo = 300,      // +index
    kTodoDel = 400,   // +index
};
} // namespace

Panel::Panel(Output* o) : LayerSurface(panelConfig(o)) {
    fade_.ms = 220;
    sheet_.ms = 320;
    using namespace kit;
    dock_ = {
        {"Wi-Fi", "wifi", "wifi_off", kCookie, [] { return dbus::network().wifiEnabled; }, [](bool v) { dbus::setWifi(v); }, {}},
        {"Bluetooth", "bluetooth", "bluetooth_disabled", kClover, [] { return dbus::bluetooth().powered; },
         [](bool v) { dbus::setBluetooth(v); }, {}},
        {"Always awake", "coffee", "coffee", kSun, [] { return toggles::state().awake; },
         [](bool v) { toggles::setAwake(v); }, {}},
    };
    more_ = {
        {"Silent", "notifications_off", "notifications", kFlower, [] { return dbus::doNotDisturb; },
         [](bool v) { dbus::doNotDisturb = v; }, {}},
        {"Night light", "nightlight", "nightlight", kScallop6, [] { return toggles::state().nightLight; },
         [](bool v) { toggles::setNightLight(v); }, {}},
        {"Airplane mode", "flight", "flight", kCookie, [] { return toggles::state().airplane; },
         [](bool v) { toggles::setAirplane(v); }, {}},
        {"Mic off", "mic_off", "mic", kClover, [] { return toggles::state().micMuted; },
         [](bool v) { toggles::setMicMuted(v); }, {}},
        {"Power saver", "energy_savings_leaf", "energy_savings_leaf", kFlower,
         [] { return dbus::powerProfile() == "power-saver"; },
         [](bool v) { dbus::setPowerProfile(v ? "power-saver" : "balanced"); }, {}},
        {"Dark mode", "dark_mode", "light_mode", kSun, [] { return toggles::state().darkMode; },
         [](bool v) { toggles::setDarkMode(v); }, {}},
    };
    for (auto* list : {&dock_, &more_})
        for (auto& t : *list) t.anim.ms = 320;
}

Panel::~Panel() {
    for (int t : {scanTimer_, spinTimer_})
        if (t) Loop::get().cancelTimer(t);
    if (sheetOpen_ && sheetKind_ == Sheet::Bluetooth) dbus::setDiscovery(false);
    for (auto& [k, t] : art_) freeTexture(t);
}

void Panel::setSheet(Sheet k) {
    const Sheet prev = sheetOpen_ ? sheetKind_ : Sheet::None;
    if (k == prev) return;
    if (prev == Sheet::Bluetooth) dbus::setDiscovery(false);
    if (scanTimer_) Loop::get().cancelTimer(scanTimer_), scanTimer_ = 0;
    pwSsid_.clear(), password_.clear();
    sheetOpen_ = k != Sheet::None;
    if (sheetOpen_) {
        if (sheetKind_ != k) sheet_.snap(0); // switching sheets: replay the entrance
        sheetKind_ = k;
    }
    sheet_.set(sheetOpen_ ? 1.f : 0.f);
    if (k == Sheet::Wifi) {
        wifi::rescan();
        scanTimer_ = Loop::get().addTimer(20000, true, [] { wifi::rescan(); });
    }
    if (k == Sheet::Bluetooth && dbus::bluetooth().powered) dbus::setDiscovery(true);
    redraw();
}

void Panel::open(Sheet sheet) {
    closing_ = false;
    todoEditing_ = false, todoText_.clear();
    query_.clear();
    selected_ = 0;
    results_.clear();
    clipLoaded_ = false; // re-read clipboard history each time the panel opens
    sheetOpen_ = false;
    sheet_.snap(0);
    if (sheet != Sheet::None) Loop::get().defer([this, sheet] { setSheet(sheet); });
    for (auto* list : {&dock_, &more_})
        for (auto& t : *list) t.anim.snap(t.get() ? 1.f : 0.f);
    toggles::refreshMic();
    if (!visible()) {
        fade_.snap(0);
        show();
    }
    fade_.ms = 420;
    zoomAmp_ = 0.14f;
    fade_.set(1);
    redraw();
}

void Panel::close() {
    if (!visible()) return;
    setSheet(Sheet::None);
    closing_ = true;
    fade_.ms = 200;
    zoomAmp_ = 0.06f;
    fade_.set(0);
    redraw();
}

void Panel::drawToggle(Painter& p, Toggle& t, int id, float x, float y, float size) {
    const float v = t.anim.value();
    kit::toggle(p, x, y, size, t.shape, v, v > 0.5f ? t.iconOn : t.iconOff, hits_.hovered == id, fade_v_);
    hits_.add(id, x, y, size, size, [&t] {
        const bool on = !t.get();
        t.set(on);
        t.anim.set(on ? 1.f : 0.f);
    });
}

const Texture& Panel::art(const std::string& url) {
    static const Texture none;
    if (url.empty()) return none;
    if (auto it = art_.find(url); it != art_.end()) return it->second;
    if (url.starts_with("file://")) {
        art_[url] = loadImage(urlDecode(url.substr(7)), 720);
        return art_[url];
    }
    if ((url.starts_with("http://") || url.starts_with("https://")) && !artPending_[url]) {
        artPending_[url] = true;
        const std::string dir = homePath(".cache/myshell/art");
        std::filesystem::create_directories(dir);
        const std::string file = dir + "/" + std::to_string(std::hash<std::string>{}(url));
        sys::run({"curl", "-sf", "--max-time", "10", "-o", file, url}, [this, url, file](std::string) {
            art_[url] = loadImage(file, 720);
            redraw();
        });
    }
    return none;
}

void Panel::paint(Painter& p) {
    const auto& th = Theme::get();
    const float w = float(width()), h = float(height());
    fade_v_ = fade_.value();
    if (closing_ && !fade_.running()) {
        Loop::get().defer([this] { if (closing_) hide(); });
        p.clear({0, 0, 0, 0});
        return;
    }
    hits_.clear();
    p.clear({0, 0, 0, 0});
    p.rect(0, 0, w, h, 0, Color{0, 0, 0, 0.6f * fade_v_});

    // Content arrives from "above" the screen: it starts oversized and
    // invisible, then shrinks into place while it fades in.
    const float zoom = 1 + zoomAmp_ * (1 - fade_v_);
    p.transform(zoom, w / 2 * (1 - zoom), h / 2 * (1 - zoom));
    const float lift = 0;

    // ---- row 1: search ----
    const float padX = 96, top = 72 + lift, bottom = 64;
    const float W = w - 2 * padX;
    const float colW = (W - 11 * 32) / 12;
    auto colX = [&](int i) { return padX + i * (colW + 32); };
    auto span = [&](int n) { return n * colW + (n - 1) * 32; };

    const TextStyle searchSt{Font::Sans, 52, 300, col(th.onSurface)};
    const TextStyle hint{Font::Sans, 14, 700, col(th.onSurfaceVariant), 3};
    const float searchBase = top + text::capHeight(searchSt) + 10;
    if (query_.empty()) {
        TextStyle ph = searchSt;
        ph.color = col(th.onSurfaceVariant.alpha(0.6f));
        text::drawBaseline(p, "What do you want to do?", colX(0), searchBase, ph);
    } else {
        const float tw = text::drawBaseline(p, text::elide(query_, searchSt, span(8) - 160), colX(0), searchBase, searchSt);
        p.rect(colX(0) + tw + 4, searchBase - text::capHeight(searchSt) - 4, 3, text::capHeight(searchSt) + 14, 1.5f,
               col(th.primary));
    }
    const float underline = searchBase + 22;
    p.rect(colX(0), underline, span(8), 3, 1.5f, col(th.primary));
    const std::string enter = "ENTER ↵";
    text::drawBaseline(p, enter, colX(0) + span(8) - text::width(enter, hint), searchBase, hint);

    // ---- footer geometry ----
    const float fy = h - bottom - 48 + lift;
    const float hair = fy - 18;
    const float y0 = underline + 3 + 40, y1 = hair - 40;

    if (query_.starts_with(";")) paintClipboard(p, y0, y1);
    else if (!query_.empty()) paintSearch(p, y0, y1);
    else paintHome(p, y0, y1);

    p.rect(padX, hair, W, 1, 0, Color{1, 1, 1, 0.18f * fade_v_});
    paintFooter(p, fy, fy + 24);
    paintSheet(p);

    // Transitions run at full frame rate; the slow spin of "on" shapes only
    // needs ~30 fps, which keeps the panel cheap while it sits open.
    bool fast = fade_.running() || sheet_.running();
    bool spin = sheetOpen_ || (dbus::media().playing && query_.empty());
    for (auto* list : {&dock_, &more_})
        for (auto& t : *list) fast = fast || t.anim.running(), spin = spin || t.get();
    animate(fast);
    if (!fast && spin && !spinTimer_)
        spinTimer_ = Loop::get().addTimer(33, false, [this] { spinTimer_ = 0; if (visible()) redraw(); });
}

void Panel::paintSearch(Painter& p, float y0, float y1) {
    const auto& th = Theme::get();
    const float x = 96;
    const float rowH = 76;
    const int maxRows = std::max(1, int((y1 - y0) / rowH));
    results_ = apps::search(query_, size_t(std::min(maxRows, 8)));
    if (selected_ >= int(results_.size())) selected_ = std::max(0, int(results_.size()) - 1);
    const TextStyle label{Font::Sans, 14, 700, col(th.onSurfaceVariant), 3};
    text::draw(p, results_.empty() ? "NO APPS MATCH · ENTER RUNS IT AS A COMMAND" : "APPS", x, y0, label);
    float y = y0 + 36;
    const float rowW = std::min(900.f, float(width()) - 192);
    for (size_t i = 0; i < results_.size(); ++i, y += rowH) {
        const auto* a = results_[i];
        const int id = kResult + int(i);
        const bool sel = int(i) == selected_;
        if (sel || hits_.hovered == id)
            p.rect(x - 16, y, rowW, rowH - 8, 24, col(sel ? th.surfaceContainerHigh : th.surfaceContainer.alpha(0.6f)));
        const float s = 48, sy = y + (rowH - 8 - s) / 2;
        kit::shape(p, x, sy, s, sel ? kit::kCookie : kit::kPentagon, col(sel ? th.primary : th.primaryContainer));
        std::string letter = a->name.substr(0, 1);
        if (letter[0] >= 'a' && letter[0] <= 'z') letter[0] = char(letter[0] - 32);
        const TextStyle ls{Font::Sans, 22, 800, col(sel ? th.onPrimary : th.onPrimaryContainer)};
        text::drawBaseline(p, letter, x + s / 2 - text::width(letter, ls) / 2, sy + s / 2 + text::capHeight(ls) / 2, ls);
        const TextStyle name{Font::Sans, 26, sel ? 700.f : 500.f, col(sel ? th.primary : th.onSurface)};
        const TextStyle exec{Font::Sans, 14, 500, col(th.onSurfaceVariant)};
        text::draw(p, text::elide(a->name, name, rowW - 120), x + s + 20, y + 10, name);
        text::draw(p, text::elide(a->exec, exec, rowW - 120), x + s + 20, y + 44, exec);
        hits_.add(id, x - 16, y, rowW, rowH - 8, [this, i] {
            selected_ = int(i);
            launchSelected();
        });
    }
}

void Panel::paintHome(Painter& p, float y0, float y1) {
    const auto& th = Theme::get();
    const float padX = 96, W = float(width()) - 2 * padX;
    const float colW = (W - 11 * 32) / 12;
    auto colX = [&](int i) { return padX + i * (colW + 32); };
    auto span = [&](int n) { return n * colW + (n - 1) * 32; };
    const TextStyle label{Font::Sans, 14, 700, col(th.onSurfaceVariant), 3};

    // ---- masthead ----
    {
        const TextStyle day{Font::Sans, 210, 900, col(th.onSurface), -9};
        const TextStyle date{Font::Sans, 210, 200, col(th.primary), -9};
        const float b1 = y0 + text::capHeight(day);
        text::drawBaseline(p, fmt("%a."), colX(0) - 6, b1, day);
        text::drawBaseline(p, fmt("%d.%m"), colX(0) - 6, b1 + 210 * 0.82f, date);
        const TextStyle tm{Font::Sans, 64, 700, col(th.onSurface)};
        const TextStyle sub{Font::Sans, 24, 500, col(th.onSurfaceVariant)};
        const float tb = y1;
        paintTodo(p, colX(0), b1 + 210 * 0.82f + 56, span(4), tb - text::capHeight(tm) - 40);
        const float tw = text::drawBaseline(p, fmt("%-I:%M"), colX(0), tb, tm);
        text::drawBaseline(p, fmt("%P · Week %V"), colX(0) + tw + 14, tb, sub);
    }

    // ---- now playing ----
    {
        const auto& m = dbus::media();
        const float x = colX(5), cw = span(4);
        text::draw(p, "NOW PLAYING", x, y0, label);
        const float cover = std::max(120.f, std::min({360.f, cw, y1 - y0 - 250}));
        const float cy = y0 + 32;
        const Texture& tex = art(m.artUrl);
        if (tex) {
            p.image(tex, x, cy, cover, cover, 28, fade_v_, true);
        } else {
            p.rect(x, cy, cover, cover, 28, col(th.tertiaryContainer));
            text::icon(p, "music_note", x + cover / 2, cy + cover / 2, cover * 0.3f, col(th.onTertiaryContainer), 1, 400);
        }
        float y = cy + cover + 22;
        const TextStyle title{Font::Sans, 36, 800, col(th.onSurface)};
        const TextStyle sub{Font::Sans, 18, 500, col(th.onSurfaceVariant)};
        text::draw(p, text::elide(m.present ? m.title : "Nothing playing", title, cw), x, y, title);
        y += 50;
        std::string by = m.artist;
        if (!m.album.empty()) by += (by.empty() ? "" : " — ") + m.album;
        if (!m.present) by = "Play something and it shows up here";
        text::draw(p, text::elide(by, sub, cw), x, y, sub);
        y += 40;
        // controls
        const float big = 84, small = 60;
        const float cyc = y + big / 2;
        auto ctl = [&](int id, float bx, float size, kit::ShapeDef sh, Color bg, Color fg, const char* icon,
                       std::function<void()> fn) {
            if (hits_.hovered == id) bg = bg.mix(th.onSurface, 0.1f);
            // The play button spins while music plays.
            kit::shape(p, bx, cyc - size / 2, size, sh, col(bg), id == kPlay && m.playing ? kit::spin() : 0);
            text::icon(p, icon, bx + size / 2, cyc, size * 0.42f, col(fg), 1, 500);
            hits_.add(id, bx, cyc - size / 2, size, size, std::move(fn));
        };
        ctl(kPrev, x, small, kit::kScallop6, th.surfaceContainerHighest, th.onSurface, "skip_previous",
            [] { dbus::mediaPrevious(); });
        ctl(kPlay, x + small + 16, big, kit::kCookie, th.primary, th.onPrimary, m.playing ? "pause" : "play_arrow",
            [] { dbus::mediaPlayPause(); });
        ctl(kNext, x + small + 16 + big + 16, small, kit::kScallop6, th.surfaceContainerHighest, th.onSurface,
            "skip_next", [] { dbus::mediaNext(); });
    }

    // ---- calendar + notifications ----
    {
        const float x = colX(9), cw = span(3);
        text::draw(p, kit::upper(fmt("%B %Y")), x, y0, label);
        const time_t now = time(nullptr);
        tm lt;
        localtime_r(&now, &lt);
        tm first = lt;
        first.tm_mday = 1;
        mktime(&first);
        const int lead = (first.tm_wday + 6) % 7; // Monday first
        tm next = first;
        next.tm_mon += 1;
        mktime(&next);
        const int days = int(std::lround(difftime(mktime(&next), mktime(&first)) / 86400));
        const float cell = cw / 7, rowH = std::min(cell, 46.f);
        float y = y0 + 34;
        const char* names[] = {"M", "T", "W", "T", "F", "S", "S"};
        const TextStyle head{Font::Sans, 13, 700, col(th.onSurfaceVariant)};
        for (int i = 0; i < 7; ++i)
            text::drawBaseline(p, names[i], x + i * cell + cell / 2 - text::width(names[i], head) / 2, y + 14, head);
        y += 30;
        const TextStyle dayS{Font::Sans, 16, 500, col(th.onSurface)};
        const TextStyle todayS{Font::Sans, 16, 800, col(th.onPrimary)};
        for (int d = 1; d <= days; ++d) {
            const int idx = lead + d - 1;
            const float cx = x + (idx % 7) * cell + cell / 2, cyy = y + (idx / 7) * rowH + rowH / 2;
            const std::string s = std::to_string(d);
            const bool today = d == lt.tm_mday;
            if (today) {
                const float sz = std::min(cell, rowH) + 4;
                kit::shape(p, cx - sz / 2, cyy - sz / 2, sz, kit::kSun, col(th.primary));
            }
            const auto& st = today ? todayS : dayS;
            text::drawBaseline(p, s, cx - text::width(s, st) / 2, cyy + text::capHeight(st) / 2, st);
        }
        const int rows = (lead + days + 6) / 7;
        y += rows * rowH + 32;

        const auto& notes = dbus::notifications();
        text::draw(p, "NOTIFICATIONS · " + std::to_string(notes.size()), x, y, label);
        y += 30;
        const TextStyle app{Font::Sans, 12, 700, col(th.primary), 2};
        const TextStyle sum{Font::Sans, 17, 700, col(th.onSurface)};
        const TextStyle body{Font::Sans, 15, 400, col(th.onSurfaceVariant)};
        if (notes.empty()) {
            text::draw(p, "All caught up", x, y + 6, body);
        }
        int i = 0;
        for (const auto& n : notes) {
            if (i == 2 || y + 84 > y1) break;
            if (i > 0) p.rect(x, y, cw, 1, 0, Color{1, 1, 1, 0.18f * fade_v_});
            const int id = kNote + i;
            if (hits_.hovered == id) p.rect(x - 8, y + 4, cw + 16, 76, 12, col(th.onSurface.alpha(0.06f)));
            text::draw(p, kit::upper(n.app.empty() ? "notification" : n.app), x, y + 14, app);
            text::draw(p, text::elide(n.summary, sum, cw), x, y + 32, sum);
            text::draw(p, text::elide(n.body, body, cw), x, y + 56, body);
            const uint32_t nid = n.id;
            hits_.add(id, x - 8, y + 4, cw + 16, 76, [nid] { dbus::dismissNotification(nid); });
            y += 84;
            ++i;
        }
    }
}

// A minimal todo list under the date: tick to finish, hover to delete,
// "Add a task" takes typing until Enter / Esc.
void Panel::paintTodo(Painter& p, float x, float y, float w, float bottom) {
    const auto& th = Theme::get();
    const auto& items = todo::items();
    const float rowH = 38;
    if (bottom - y < 24 + rowH) return; // no room on this screen
    size_t left = 0;
    for (const auto& it : items) left += !it.done;
    const TextStyle label{Font::Sans, 14, 700, col(th.onSurfaceVariant), 3};
    text::draw(p, items.empty() ? "TO DO" : left ? "TO DO · " + std::to_string(left) + " LEFT" : "TO DO · ALL DONE", x, y,
               label);
    float ry = y + 28;
    const TextStyle task{Font::Sans, 18, 500, col(th.onSurface)};
    TextStyle doneSt = task;
    doneSt.color = col(th.onSurfaceVariant.alpha(0.6f));
    const int fit = std::max(0, int((bottom - ry) / rowH) - 1); // keep a row for "Add"
    const size_t shown = std::min(items.size(), size_t(fit));
    for (size_t i = 0; i < shown; ++i, ry += rowH) {
        const auto& it = items[i];
        const int id = kTodo + int(i), del = kTodoDel + int(i);
        const bool hover = hits_.hovered == id || hits_.hovered == del;
        if (hover) p.rect(x - 10, ry, w + 20, rowH - 4, 12, col(th.onSurface.alpha(0.06f)));
        const float cy = ry + (rowH - 4) / 2, bs = 20;
        if (it.done) {
            p.rect(x, cy - bs / 2, bs, bs, 6, col(th.primary));
            text::icon(p, "check", x + bs / 2, cy, 16, col(th.onPrimary), 1, 700);
        } else {
            p.border(x, cy - bs / 2, bs, bs, 6, 2, col(th.onSurfaceVariant));
        }
        const auto& st = it.done ? doneSt : task;
        const std::string t = text::elide(it.text, st, w - bs - 14 - 36);
        const float tw = text::drawBaseline(p, t, x + bs + 14, cy + text::capHeight(st) / 2, st);
        if (it.done) p.rect(x + bs + 12, cy - 1, tw + 4, 2, 1, doneSt.color);
        hits_.add(id, x - 10, ry, w + 20, rowH - 4, [i] { todo::toggle(i); });
        if (hover) {
            text::icon(p, "close", x + w - 12, cy, 20, col(hits_.hovered == del ? th.error : th.onSurfaceVariant), 0, 500);
            hits_.add(del, x + w - 28, ry, 38, rowH - 4, [i] { todo::remove(i); });
        }
    }
    if (shown < items.size()) {
        // Out of room: say how many are hidden instead of the add row.
        text::draw(p, "+" + std::to_string(items.size() - shown) + " more", x + 34, ry + 8, doneSt);
        return;
    }
    const float cy = ry + (rowH - 4) / 2;
    if (todoEditing_) {
        p.rect(x - 10, ry, w + 20, rowH - 4, 12, col(th.surfaceContainerHigh));
        text::icon(p, "add", x + 10, cy, 22, col(th.primary), 0, 600);
        const std::string t = text::elide(todoText_, task, w - 60);
        const float tw = t.empty() ? 0 : text::drawBaseline(p, t, x + 34, cy + text::capHeight(task) / 2, task);
        if (t.empty()) {
            TextStyle ph = task;
            ph.color = col(th.onSurfaceVariant.alpha(0.6f));
            text::drawBaseline(p, "Type a task, Enter to add", x + 34, cy + text::capHeight(task) / 2, ph);
        }
        p.rect(x + 34 + tw + 2, cy - 11, 2, 22, 1, col(th.primary));
        hits_.add(kTodoAdd, x - 10, ry, w + 20, rowH - 4, nullptr);
    } else {
        const bool hover = hits_.hovered == kTodoAdd;
        if (hover) p.rect(x - 10, ry, w + 20, rowH - 4, 12, col(th.onSurface.alpha(0.06f)));
        TextStyle ph = task;
        ph.color = col(hover ? th.onSurface : th.onSurfaceVariant);
        text::icon(p, "add", x + 10, cy, 22, ph.color, 0, 600);
        text::drawBaseline(p, "Add a task", x + 34, cy + text::capHeight(task) / 2, ph);
        hits_.add(kTodoAdd, x - 10, ry, w + 20, rowH - 4, [this] { todoEditing_ = true, todoText_.clear(); });
    }
}

void Panel::paintFooter(Painter& p, float fy, float cy) {
    const auto& th = Theme::get();
    const float w = float(width());
    // workspaces 01-10
    const auto& hs = hypr::state();
    const int base = hs.active > 0 ? ((hs.active - 1) / 10) * 10 : 0;
    float x = 96;
    for (int i = 0; i < 10; ++i) {
        const int id = base + i + 1;
        char buf[8];
        snprintf(buf, sizeof buf, "%02d", id);
        TextStyle s{Font::Sans, 44, 300, col(Color{1, 1, 1, 0.25f})};
        if (id == hs.active) s.weight = 900, s.color = col(th.primary);
        else if (hs.occupied(id)) s.color = col(th.onSurface);
        if (hits_.hovered == kWs + i && id != hs.active) s.color = col(th.onSurface.alpha(0.8f));
        const float tw = text::width(buf, s);
        text::drawBaseline(p, buf, x, cy + text::capHeight(s) / 2, s);
        hits_.add(kWs + i, x - 6, fy - 8, tw + 12, 64, [this, id] {
            hypr::focusWorkspace(id);
            close();
        });
        x += tw + 22;
    }

    // dock, right aligned
    float r = w - 96;
    const float size = 56, ty = cy - size / 2;
    {
        r -= size;
        const float t = sheet_.value();
        Color bg = th.tertiaryContainer.mix(th.tertiary, t);
        if (hits_.hovered == kMoreButton) bg = bg.mix(th.onSurface, 0.08f);
        kit::morph(p, r, ty, size, kit::kGem, kit::kFlower, t, col(bg), kit::spin());
        text::icon(p, t > 0.5f ? "keyboard_arrow_down" : "keyboard_arrow_up", r + size / 2, cy, 26,
                   col(th.onTertiaryContainer.mix(th.onTertiary, t)), 1, 600);
        hits_.add(kMoreButton, r, ty, size, size, [this] {
            setSheet(sheetOpen_ && sheetKind_ == Sheet::More ? Sheet::None : Sheet::More);
        });
    }
    for (int i = int(dock_.size()) - 1; i >= 0; --i) {
        r -= size + 12;
        drawToggle(p, dock_[i], kDock + i, r, ty, size);
        // Left click flips Wi-Fi / Bluetooth; right click opens their sheet.
        if (i < 2) {
            const Sheet k = i == 0 ? Sheet::Wifi : Sheet::Bluetooth;
            if (sheetOpen_ && sheetKind_ == k) p.rect(r + size / 2 - 3, ty + size + 6, 6, 6, 3, col(th.primary));
        }
    }
    r -= 28;
    p.rect(r, cy - 24, 1, 48, 0, Color{1, 1, 1, 0.18f * fade_v_});
    r -= 28;
    const auto& st = sys::stats();
    std::string stats = "RAM " + std::to_string(int(st.ram * 100)) + "% · CPU " + std::to_string(int(st.cpu * 100)) +
                        "% · " + std::to_string(int(st.tempC)) + "°C";
    if (st.battery >= 0) stats += " · BATTERY " + std::to_string(st.battery) + "%";
    const TextStyle hint{Font::Sans, 14, 700, col(th.onSurfaceVariant), 3};
    const float sw = text::width(stats, hint);
    if (r - sw > x) text::drawBaseline(p, stats, r - sw, cy + text::capHeight(hint) / 2, hint);
}

namespace {
enum SheetId { kSwitch = 500, kRefresh, kPwConnect, kRow = 600, kRowAction = 700 };
constexpr float kSheetW = 660, kPad = 28, kHeader = 64, kRowH = 58, kPwH = 60;
const char* signalIcon(int s) {
    return s >= 75 ? "signal_wifi_4_bar" : s >= 50 ? "network_wifi_3_bar" : s >= 25 ? "network_wifi_2_bar" : "network_wifi_1_bar";
}
const char* btIcon(const std::string& i) {
    if (i.starts_with("audio-head")) return "headphones";
    if (i.starts_with("audio")) return "speaker";
    if (i == "input-mouse") return "mouse";
    if (i == "input-keyboard") return "keyboard";
    if (i == "input-gaming") return "sports_esports";
    if (i.starts_with("phone")) return "smartphone";
    if (i == "computer") return "computer";
    return "bluetooth";
}
} // namespace

float Panel::sheetHeight() const {
    switch (sheetKind_) {
    case Sheet::Wifi: {
        const size_t n = dbus::network().wifiEnabled ? std::min<size_t>(7, std::max<size_t>(1, wifi::networks().size())) : 1;
        return kPad + kHeader + n * kRowH + (pwSsid_.empty() ? 0 : kPwH) + kPad - 8;
    }
    case Sheet::Bluetooth: {
        const size_t n = dbus::bluetooth().powered ? std::min<size_t>(7, std::max<size_t>(1, dbus::bluetoothDevices().size())) : 1;
        return kPad + kHeader + n * kRowH + kPad - 8;
    }
    default: return kPad * 2 + 3 * 64 + 2 * 8;
    }
}

void Panel::paintSheet(Painter& p) {
    const float t = sheet_.value();
    if (t <= 0.01f || sheetKind_ == Sheet::None) return;
    const auto& th = Theme::get();
    const float sh = sheetHeight();
    const float x = float(width()) - 96 - kSheetW;
    const float y = float(height()) - 150 - sh + (1 - t) * 16;
    const float keep = fade_v_;
    fade_v_ = t * fade_v_;
    p.rect4(x, y, kSheetW, sh, 40, 40, 12, 40, col(th.surfaceContainerLow));
    hits_.add(999, x, y, kSheetW, sh, nullptr); // swallow clicks on the sheet background
    if (sheetKind_ == Sheet::More) paintMore(p, x, y, kSheetW);
    else if (sheetKind_ == Sheet::Wifi) paintWifi(p, x, y, kSheetW);
    else paintBluetooth(p, x, y, kSheetW);
    fade_v_ = keep;
}

void Panel::paintMore(Painter& p, float x, float y, float sw) {
    const auto& th = Theme::get();
    const float pad = kPad, rowH = 64, gapR = 8;
    const float colw = (sw - pad * 2 - 24) / 2;
    const TextStyle name{Font::Sans, 17, 600, col(th.onSurface)};
    const TextStyle state{Font::Sans, 14, 600, col(th.onSurfaceVariant)};
    for (size_t i = 0; i < more_.size(); ++i) {
        const float cx = x + pad + (i / 3) * (colw + 24);
        const float ry = y + pad + (i % 3) * (rowH + gapR);
        const int id = kMore + int(i);
        if (hits_.hovered == id) p.rect(cx - 8, ry, colw + 16, rowH, 20, col(th.onSurface.alpha(0.06f)));
        drawToggle(p, more_[i], id, cx, ry + (rowH - 48) / 2, 48);
        hits_.list.back().x = cx - 8, hits_.list.back().w = colw + 16, hits_.list.back().y = ry, hits_.list.back().h = rowH;
        text::drawBaseline(p, more_[i].name, cx + 64, ry + rowH / 2 + text::capHeight(name) / 2, name);
        const std::string s = more_[i].get() ? "On" : "Off";
        text::drawBaseline(p, s, cx + colw - text::width(s, state), ry + rowH / 2 + text::capHeight(state) / 2, state);
    }
}

// Material 3 switch.
void Panel::drawSwitch(Painter& p, int id, float x, float y, bool on, std::function<void()> fn) {
    const auto& th = Theme::get();
    const float w = 52, h = 32;
    if (on) {
        p.rect(x, y, w, h, h / 2, col(th.primary));
        p.circle(x + w - h / 2, y + h / 2, 12, col(th.onPrimary));
        text::icon(p, "check", x + w - h / 2, y + h / 2, 16, col(th.primary), 1, 700);
    } else {
        p.rect(x, y, w, h, h / 2, col(th.surfaceContainerHighest));
        p.border(x, y, w, h, h / 2, 2, col(th.outline));
        p.circle(x + h / 2, y + h / 2, 8, col(th.outline));
    }
    if (hits_.hovered == id) p.circle(on ? x + w - h / 2 : x + h / 2, y + h / 2, 20, col(th.onSurface.alpha(0.08f)));
    hits_.add(id, x - 4, y - 4, w + 8, h + 8, std::move(fn));
}

void Panel::paintWifi(Painter& p, float x, float y, float w) {
    const auto& th = Theme::get();
    const auto& net = dbus::network();
    const float lx = x + kPad, rx = x + w - kPad;
    const TextStyle title{Font::Sans, 22, 700, col(th.onSurface)};
    const TextStyle sub{Font::Sans, 14, 500, col(th.onSurfaceVariant)};
    const TextStyle name{Font::Sans, 16, 600, col(th.onSurface)};
    const TextStyle action{Font::Sans, 14, 700, col(th.primary)};
    text::draw(p, "Wi-Fi", lx, y + kPad - 4, title);
    const std::string state = !net.wifiEnabled ? "Off" : wifi::scanning() ? "Searching for networks…"
                              : net.connected && net.wireless ? "Connected to " + net.name : "Not connected";
    text::draw(p, state, lx, y + kPad + 26, sub);
    drawSwitch(p, kSwitch, rx - 52, y + kPad, net.wifiEnabled, [] {
        dbus::setWifi(!dbus::network().wifiEnabled);
        Loop::get().addTimer(3000, false, [] { wifi::scan(); });
    });
    if (net.wifiEnabled) {
        const float bx = rx - 52 - 16 - 40, by = y + kPad - 4;
        if (hits_.hovered == kRefresh) p.circle(bx + 20, by + 20, 20, col(th.onSurface.alpha(0.08f)));
        text::icon(p, "refresh", bx + 20, by + 20, 22, col(th.onSurfaceVariant), 0, 500);
        hits_.add(kRefresh, bx, by, 40, 40, [] { wifi::rescan(); });
    }
    float ry = y + kPad + kHeader;
    if (!net.wifiEnabled || wifi::networks().empty()) {
        text::draw(p, !net.wifiEnabled ? "Turn Wi-Fi on to see networks" : "Looking for networks…", lx, ry + 18, sub);
        return;
    }
    const auto& nets = wifi::networks();
    for (size_t i = 0; i < nets.size() && i < 7; ++i, ry += kRowH) {
        const auto& n = nets[i];
        const int id = kRow + int(i);
        const bool typing = pwSsid_ == n.ssid;
        if (hits_.hovered == id || typing)
            p.rect(lx - 10, ry, w - 2 * kPad + 20, kRowH - 4 + (typing ? kPwH : 0), 20, col(th.onSurface.alpha(0.06f)));
        const float s = 40, sy = ry + (kRowH - 4 - s) / 2;
        if (n.active) kit::shape(p, lx, sy, s, kit::kCookie, col(th.primary), kit::spin());
        else kit::shape(p, lx, sy, s, kit::kPentagon, col(th.surfaceContainerHighest));
        text::icon(p, signalIcon(n.signal), lx + s / 2, sy + s / 2, 20, col(n.active ? th.onPrimary : th.onSurfaceVariant),
                   1, 500);
        std::string st = wifi::status(n.ssid);
        if (st.empty()) st = n.active ? "Connected" : n.known ? "Saved" : n.secure ? "Secured" : "Open";
        const float tx = lx + s + 16;
        text::draw(p, text::elide(n.ssid, name, rx - tx - 110), tx, ry + 9, name);
        TextStyle ss = sub;
        if (st.starts_with("Couldn") || st.starts_with("Wrong")) ss.color = col(th.error);
        text::draw(p, st, tx, ry + 31, ss);
        if (n.active) {
            const std::string d = "Disconnect";
            const float dw = text::width(d, action);
            text::drawBaseline(p, d, rx - dw, ry + (kRowH - 4) / 2 + text::capHeight(action) / 2, action);
            const std::string ssid = n.ssid;
            hits_.add(kRowAction + int(i), rx - dw - 8, ry, dw + 16, kRowH - 4, [ssid] { wifi::disconnect(ssid); });
        } else if (n.secure && !n.known) {
            text::icon(p, "lock", rx - 12, ry + (kRowH - 4) / 2, 18, col(th.onSurfaceVariant), 1, 500);
        }
        const std::string ssid = n.ssid;
        const bool needPw = n.secure && !n.known && !n.active;
        hits_.add(id, lx - 10, ry, w - 2 * kPad + 20, kRowH - 4, [this, ssid, needPw, active = n.active] {
            if (active) return;
            if (needPw) { pwSsid_ = pwSsid_ == ssid ? "" : ssid; password_.clear(); }
            else wifi::connect(ssid);
        });
        if (typing) {
            // password field + connect button
            const float fy = ry + kRowH - 4, fx = tx, bw = 110, fw = rx - fx - bw - 10;
            p.rect(fx, fy, fw, 44, 22, col(th.surfaceContainerHighest));
            if (password_.empty()) text::draw(p, "Password", fx + 18, fy + 12, sub);
            else
                for (size_t k = 0; k < std::min<size_t>(password_.size(), size_t((fw - 40) / 14)); ++k)
                    p.circle(fx + 22 + k * 14, fy + 22, 4, col(th.onSurface));
            p.rect(fx + 18 + (password_.empty() ? 0 : std::min<float>(password_.size(), (fw - 40) / 14) * 14), fy + 11,
                   2, 22, 1, col(th.primary)); // caret
            Color bb = th.primary;
            if (hits_.hovered == kPwConnect) bb = bb.mix(th.onPrimary, 0.1f);
            p.rect(rx - bw, fy, bw, 44, 22, col(bb));
            const TextStyle bt{Font::Sans, 15, 700, col(th.onPrimary)};
            text::drawBaseline(p, "Connect", rx - bw / 2 - text::width("Connect", bt) / 2, fy + 22 + text::capHeight(bt) / 2, bt);
            hits_.add(kPwConnect, rx - bw, fy, bw, 44, [this] {
                if (password_.empty()) return;
                wifi::connect(pwSsid_, password_);
                password_.assign(password_.size(), '\0');
                password_.clear(), pwSsid_.clear();
            });
            ry += kPwH;
        }
    }
}

void Panel::paintBluetooth(Painter& p, float x, float y, float w) {
    const auto& th = Theme::get();
    const auto& bt = dbus::bluetooth();
    const float lx = x + kPad, rx = x + w - kPad;
    const TextStyle title{Font::Sans, 22, 700, col(th.onSurface)};
    const TextStyle sub{Font::Sans, 14, 500, col(th.onSurfaceVariant)};
    const TextStyle name{Font::Sans, 16, 600, col(th.onSurface)};
    const TextStyle action{Font::Sans, 14, 700, col(th.primary)};
    text::draw(p, "Bluetooth", lx, y + kPad - 4, title);
    const std::string state = !bt.available ? "No Bluetooth adapter" : !bt.powered ? "Off"
                              : !bt.device.empty() ? "Connected to " + bt.device
                              : bt.discovering ? "Searching for devices…" : "On";
    text::draw(p, state, lx, y + kPad + 26, sub);
    drawSwitch(p, kSwitch, rx - 52, y + kPad, bt.powered, [] {
        const bool on = !dbus::bluetooth().powered;
        dbus::setBluetooth(on);
        if (on) Loop::get().addTimer(1500, false, [] { dbus::setDiscovery(true); });
    });
    float ry = y + kPad + kHeader;
    const auto devs = dbus::bluetoothDevices();
    if (!bt.powered || devs.empty()) {
        text::draw(p, !bt.powered ? "Turn Bluetooth on to see devices" : "Looking for devices…", lx, ry + 18, sub);
        return;
    }
    for (size_t i = 0; i < devs.size() && i < 7; ++i, ry += kRowH) {
        const auto& d = devs[i];
        const int id = kRow + int(i);
        if (hits_.hovered == id) p.rect(lx - 10, ry, w - 2 * kPad + 20, kRowH - 4, 20, col(th.onSurface.alpha(0.06f)));
        const float s = 40, sy = ry + (kRowH - 4 - s) / 2;
        if (d.connected) kit::shape(p, lx, sy, s, kit::kClover, col(th.primary), kit::spin());
        else kit::shape(p, lx, sy, s, kit::kPentagon, col(th.surfaceContainerHighest));
        text::icon(p, btIcon(d.icon), lx + s / 2, sy + s / 2, 20, col(d.connected ? th.onPrimary : th.onSurfaceVariant), 1, 500);
        std::string st = d.status;
        if (st.empty()) st = d.connected ? "Connected" : d.paired ? "Paired" : "Tap to pair";
        const float tx = lx + s + 16;
        text::draw(p, text::elide(d.name, name, rx - tx - 110), tx, ry + 9, name);
        TextStyle ss = sub;
        if (st.starts_with("Couldn")) ss.color = col(th.error);
        text::draw(p, st, tx, ry + 31, ss);
        const std::string path = d.path;
        if (d.connected) {
            const std::string dl = "Disconnect";
            const float dw = text::width(dl, action);
            text::drawBaseline(p, dl, rx - dw, ry + (kRowH - 4) / 2 + text::capHeight(action) / 2, action);
            hits_.add(kRowAction + int(i), rx - dw - 8, ry, dw + 16, kRowH - 4, [path] { dbus::btDisconnect(path); });
        }
        hits_.add(id, lx - 10, ry, w - 2 * kPad + 20, kRowH - 4, [path, conn = d.connected, paired = d.paired] {
            if (conn) return;
            if (paired) dbus::btConnect(path);
            else dbus::btPair(path);
        });
    }
}

// ";" in the search box: clipboard history from cliphist, filtered by what follows.
void Panel::paintClipboard(Painter& p, float y0, float y1) {
    const auto& th = Theme::get();
    const float x = 96, rowH = 64;
    if (!clipLoaded_ && !clipLoading_) {
        clipLoading_ = true;
        sys::run({"cliphist", "list"}, [this](std::string out) {
            clipAll_.clear();
            size_t pos = 0;
            while (pos < out.size()) {
                size_t end = out.find('\n', pos);
                if (end == std::string::npos) end = out.size();
                if (end > pos) clipAll_.push_back(out.substr(pos, end - pos));
                pos = end + 1;
            }
            clipLoaded_ = true, clipLoading_ = false;
            redraw();
        });
    }
    // filter (case-insensitive) on the text after ";"
    std::string q = query_.substr(1);
    while (!q.empty() && q.front() == ' ') q.erase(0, 1);
    auto lower = [](std::string v) {
        for (auto& c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
        return v;
    };
    const std::string lq = lower(q);
    const int maxRows = std::max(1, int((y1 - y0 - 36) / rowH));
    clip_.clear();
    for (const auto& line : clipAll_) {
        if (int(clip_.size()) >= maxRows) break;
        const size_t tab = line.find('\t');
        const std::string preview = tab == std::string::npos ? line : line.substr(tab + 1);
        if (lq.empty() || lower(preview).find(lq) != std::string::npos) clip_.push_back(line);
    }
    if (selected_ >= int(clip_.size())) selected_ = std::max(0, int(clip_.size()) - 1);

    const TextStyle label{Font::Sans, 14, 700, col(th.onSurfaceVariant), 3};
    text::draw(p, !clipLoaded_ ? "CLIPBOARD · LOADING" : clip_.empty() ? "CLIPBOARD · NOTHING MATCHES"
                                                                      : "CLIPBOARD · ENTER COPIES", x, y0, label);
    float y = y0 + 36;
    const float rowW = std::min(1100.f, float(width()) - 192);
    const TextStyle txt{Font::Sans, 20, 500, col(th.onSurface)};
    const TextStyle txtSel{Font::Sans, 20, 700, col(th.primary)};
    for (size_t i = 0; i < clip_.size(); ++i, y += rowH) {
        const int id = kResult + int(i);
        const bool sel = int(i) == selected_;
        if (sel || hits_.hovered == id)
            p.rect(x - 16, y, rowW, rowH - 8, 20, col(sel ? th.surfaceContainerHigh : th.surfaceContainer.alpha(0.6f)));
        const size_t tab = clip_[i].find('\t');
        std::string preview = tab == std::string::npos ? clip_[i] : clip_[i].substr(tab + 1);
        const bool image = preview.starts_with("[[ binary data");
        if (image) preview = "Image" + preview.substr(14, preview.size() > 17 ? preview.size() - 17 : 0);
        const float s = 40, sy = y + (rowH - 8 - s) / 2;
        kit::shape(p, x, sy, s, sel ? kit::kCookie : kit::kPentagon, col(sel ? th.primary : th.primaryContainer));
        text::icon(p, image ? "image" : "content_paste", x + s / 2, sy + s / 2, 20,
                   col(sel ? th.onPrimary : th.onPrimaryContainer), 1, 500);
        const auto& st = sel ? txtSel : txt;
        text::drawBaseline(p, text::elide(preview, st, rowW - s - 48), x + s + 18, y + (rowH - 8) / 2 + text::capHeight(st) / 2, st);
        hits_.add(id, x - 16, y, rowW, rowH - 8, [this, i] {
            selected_ = int(i);
            launchSelected();
        });
    }
}

void Panel::launchSelected() {
    if (query_.starts_with(";")) { // copy the chosen clipboard entry back
        if (selected_ < int(clip_.size()))
            sys::run({"sh", "-c", "printf '%s' \"$1\" | cliphist decode | wl-copy", "sh", clip_[size_t(selected_)]});
        close();
        return;
    }
    if (selected_ < int(results_.size())) apps::launch(*results_[selected_]);
    else if (!query_.empty()) sys::spawn(query_);
    close();
}

void Panel::pointerMotion(double x, double y) {
    if (hits_.move(x, y)) redraw();
}
void Panel::pointerLeave() {
    if (hits_.move(-1, -1)) redraw();
}
void Panel::pointerButton(uint32_t button, bool pressed) {
    if (!pressed || closing_) return;
    const auto& a = App::get();
    if (button == BTN_RIGHT) {
        const int h = hits_.at(a.px, a.py);
        if (h == kDock || h == kDock + 1) { // open the network / device list
            const Sheet k = h == kDock ? Sheet::Wifi : Sheet::Bluetooth;
            setSheet(sheetOpen_ && sheetKind_ == k ? Sheet::None : k);
        } else {
            close();
        }
        redraw();
        return;
    }
    if (button != BTN_LEFT) return;
    if (todoEditing_ && hits_.at(a.px, a.py) != kTodoAdd) { // clicking away keeps what was typed
        todo::add(todoText_);
        todoEditing_ = false, todoText_.clear();
    }
    const bool hit = hits_.click(a.px, a.py);
    if (!hit && sheetOpen_) setSheet(Sheet::None);
    redraw();
}

void Panel::key(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) {
    if (closing_) return;
    if (todoEditing_) { // typing a new task
        if (sym == XKB_KEY_Escape) todoEditing_ = false, todoText_.clear();
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (todoText_.empty()) todoEditing_ = false;
            todo::add(todoText_);
            todoText_.clear(); // stay in the field for the next one
        } else if (sym == XKB_KEY_BackSpace) {
            while (!todoText_.empty() && (todoText_.back() & 0xC0) == 0x80) todoText_.pop_back();
            if (!todoText_.empty()) todoText_.pop_back();
        } else if (!utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 0x20 && utf8[0] != 0x7f && todoText_.size() < 200) {
            todoText_ += utf8;
        }
        redraw();
        return;
    }
    if (!pwSsid_.empty()) { // typing a Wi-Fi password
        if (sym == XKB_KEY_Escape) pwSsid_.clear(), password_.clear();
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (!password_.empty()) {
                wifi::connect(pwSsid_, password_);
                password_.assign(password_.size(), '\0');
                password_.clear(), pwSsid_.clear();
            }
        } else if (sym == XKB_KEY_BackSpace) {
            while (!password_.empty() && (password_.back() & 0xC0) == 0x80) password_.pop_back();
            if (!password_.empty()) password_.pop_back();
        } else if (!(mods & 1) && !utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 0x20 && utf8[0] != 0x7f) {
            password_ += utf8;
        }
        redraw();
        return;
    }
    switch (sym) {
    case XKB_KEY_Escape:
        if (sheetOpen_) setSheet(Sheet::None);
        else if (!query_.empty()) query_.clear();
        else close();
        break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        if (!query_.empty()) launchSelected();
        break;
    case XKB_KEY_BackSpace:
        if (mods & 1) {
            while (!query_.empty() && query_.back() == ' ') query_.pop_back();
            while (!query_.empty() && query_.back() != ' ') query_.pop_back();
        } else {
            // drop one UTF-8 code point
            while (!query_.empty() && (query_.back() & 0xC0) == 0x80) query_.pop_back();
            if (!query_.empty()) query_.pop_back();
        }
        selected_ = 0;
        break;
    case XKB_KEY_Down:
    case XKB_KEY_Tab:
        if (selected_ + 1 < int(query_.starts_with(";") ? clip_.size() : results_.size())) ++selected_;
        break;
    case XKB_KEY_Up:
    case XKB_KEY_ISO_Left_Tab:
        if (selected_ > 0) --selected_;
        break;
    default:
        if (!(mods & 1) && !utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 0x20 && utf8[0] != 0x7f) {
            query_ += utf8;
            selected_ = 0;
        }
    }
    redraw();
}

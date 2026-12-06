#include "lock.hpp"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <linux/input-event-codes.h>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "../core/loop.hpp"
#include "../services/dbus.hpp"
#include "../services/sys.hpp"
#include "../wl/app.hpp"
#include "ext-session-lock-v1-client-protocol.h"
#include "kit.hpp"
#include "../wl/layer-shell.hpp"

namespace {

// ---------------- shared state ----------------
struct State {
    bool preview = false;
    ext_session_lock_v1* lock = nullptr;
    bool locked = false;
    bool unlocked = false; // PAM said yes and we released the lock
    Texture background;
    std::string password;
    bool checking = false;
    double failedAt = 0;
    int eventFd = -1;
    std::atomic<int> result{0};
    // power / log out buttons: the first click arms one, a second click within 3 s runs it
    int armed = 0;
    double armedAt = 0;
    // entrance: the desktop snapshot gives way to the lock screen with a random transition
    int transition = 0, variant = 0;
    double revealStart = 0;
    // exit: after a successful unlock the desktop comes back with another random
    // transition, and only then is the lock released
    bool leaving = false;
    double leaveStart = 0;
};
State g;

void redrawAll();
void beginUnlock();
void unlockAndQuit() {
    if (g.lock) {
        ext_session_lock_v1_unlock_and_destroy(g.lock);
        g.lock = nullptr;
        g.unlocked = true;
        wl_display_roundtrip(App::get().display());
    }
    Loop::get().quit();
}

// ---------------- PAM ----------------
const char* pamService() {
    for (const char* s : {"myshell", "hyprlock"})
        if (access((std::string("/etc/pam.d/") + s).c_str(), R_OK) == 0) return s;
    return "login";
}

int conversation(int n, const pam_message** msg, pam_response** resp, void* data) {
    auto* r = static_cast<pam_response*>(calloc(size_t(n), sizeof(pam_response)));
    if (!r) return PAM_BUF_ERR;
    for (int i = 0; i < n; ++i)
        if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF || msg[i]->msg_style == PAM_PROMPT_ECHO_ON)
            r[i].resp = strdup(static_cast<const char*>(data));
    *resp = r;
    return PAM_SUCCESS;
}

void authenticate() {
    if (g.checking) return;
    g.checking = true;
    std::string pw = g.password;
    std::thread([pw] {
        const passwd* pwd = getpwuid(getuid());
        pam_conv conv{conversation, const_cast<char*>(pw.c_str())};
        pam_handle_t* h = nullptr;
        int ok = pwd ? pam_start(pamService(), pwd->pw_name, &conv, &h) : PAM_ABORT;
        if (ok == PAM_SUCCESS) ok = pam_authenticate(h, 0);
        if (h) pam_end(h, ok);
        g.result = ok == PAM_SUCCESS ? 1 : 2;
        const uint64_t one = 1;
        (void)!write(g.eventFd, &one, sizeof one);
    }).detach();
}

void onAuthResult() {
    uint64_t v;
    (void)!read(g.eventFd, &v, sizeof v);
    g.checking = false;
    if (g.result == 1) {
        g.password.assign(g.password.size(), '\0');
        g.password.clear();
        beginUnlock();
        return;
    }
    g.password.clear();
    g.failedAt = kit::nowMs();
    Loop::get().addTimer(3000, false, redrawAll);
    redrawAll();
}

std::string fmt(const char* f) {
    char buf[96];
    const time_t t = time(nullptr);
    tm lt;
    localtime_r(&t, &lt);
    strftime(buf, sizeof buf, f, &lt);
    return buf;
}

// ---------------- desktop snapshot (for the entrance transition) ----------------
std::map<std::string, Texture> gDesktop; // output name -> what was on screen before locking

std::string snapPath(const std::string& output) {
    const char* dir = getenv("XDG_RUNTIME_DIR"); // private to the user (0700)
    return std::string(dir ? dir : "/tmp") + "/myshell-lock-" + output + ".ppm";
}

// Runs before the lock is requested, so it must be quick: grim gets 600 ms per output.
void captureDesktops() {
    for (Output* o : App::get().outputs()) {
        if (o->name.empty() || o->name.find_first_of("'\"$`\\") != std::string::npos) continue;
        const std::string cmd =
            "timeout 0.6 grim -t ppm -o '" + o->name + "' '" + snapPath(o->name) + "' >/dev/null 2>&1";
        (void)!std::system(cmd.c_str());
    }
}

void loadDesktops() {
    for (Output* o : App::get().outputs()) {
        const std::string path = snapPath(o->name);
        if (access(path.c_str(), R_OK) != 0) continue;
        gDesktop[o->name] = loadImage(path);
        unlink(path.c_str());
    }
}

const Texture* desktopFor(Output* o) {
    auto it = gDesktop.find(o->name);
    return it != gDesktop.end() && it->second ? &it->second : nullptr;
}

// Password accepted: play the desktop back in, then release the lock.
void beginUnlock() {
    if (g.leaving) return;
    bool haveSnapshot = false;
    for (auto& [name, t] : gDesktop) haveSnapshot = haveSnapshot || bool(t);
    if (!haveSnapshot) {
        unlockAndQuit();
        return;
    }
    g.leaving = true;
    g.leaveStart = kit::nowMs();
    g.transition = int(g.leaveStart) % 6;
    g.variant = int(g.leaveStart / 7) % 4;
    if (const char* t = getenv("MYSHELL_LOCK_TRANSITION"); g.preview && t) g.transition = atoi(t) % 6;
    redrawAll();
}

// The desktop snapshot covers whatever hasn't been revealed yet (t: 0 -> 1).
void drawReveal(Painter& p, const Texture& d, float w, float h, float t) {
    // Played backwards on unlock (t runs 1 -> 0); mirror the curve so it still
    // moves fast first and settles, instead of lingering then rushing.
    auto E = [](float x) { return g.leaving ? 1 - kit::emphasized(1 - x) : kit::emphasized(x); };
    const float e = E(t);
    switch (g.transition) {
    case 0: // fade
        p.imagePart(d, 0, 0, w, h, 0, 0, w, h, 0, 1 - e);
        break;
    case 1: { // wipe from a random side
        const float k = 1 - e;
        if (g.variant % 4 == 0) p.imagePart(d, 0, 0, w, h, w * e, 0, w * k, h);
        else if (g.variant % 4 == 1) p.imagePart(d, 0, 0, w, h, 0, 0, w * k, h);
        else if (g.variant % 4 == 2) p.imagePart(d, 0, 0, w, h, 0, h * e, w, h * k);
        else p.imagePart(d, 0, 0, w, h, 0, 0, w, h * k);
        break;
    }
    case 2: { // stripes that slide away, alternating up and down
        const int n = 10;
        const float bw = w / n;
        for (int i = 0; i < n; ++i) {
            const float ti = E(std::clamp((t - i * 0.035f) / 0.65f, 0.f, 1.f));
            const float ch = h * (1 - ti);
            const float y = i % 2 ? h - ch : 0;
            p.imagePart(d, 0, 0, w, h, i * bw, y, bw + 1, ch);
        }
        break;
    }
    case 3: { // the desktop zooms past the camera and fades
        const float sc = 1 + 0.3f * e;
        p.image(d, w / 2 * (1 - sc), h / 2 * (1 - sc), w * sc, h * sc, 0, 1 - e, true);
        break;
    }
    case 4: { // iris: the desktop shrinks into a closing circle
        const float r = std::hypot(w, h) / 2 * (1 - e);
        const float cx = w / 2, cy = h / 2;
        if (r > 0.5f) p.imagePart(d, 0, 0, w, h, cx - r, cy - r, 2 * r, 2 * r, r);
        break;
    }
    default: { // tiles: rounded squares shrink into dots, rippling from a corner
        const float tile = 96;
        const int cols = int(std::ceil(w / tile)), rows = int(std::ceil(h / tile));
        const float ox = g.variant % 2 ? w : 0, oy = g.variant % 4 >= 2 ? h : 0;
        const float maxD = std::hypot(w, h);
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) {
                const float cx = c * tile + tile / 2, cy = r * tile + tile / 2;
                const float dist = std::hypot(cx - ox, cy - oy) / maxD;
                const float ti = E(std::clamp((t - dist * 0.5f) / 0.5f, 0.f, 1.f));
                const float k = 1 - ti;
                if (k <= 0.01f) continue;
                const float sz = (tile + 3) * k; // slight overlap hides seams between full tiles
                p.imagePart(d, 0, 0, w, h, cx - sz / 2, cy - sz / 2, sz, sz, sz / 2 * ti);
            }
    }
    }
}

// ---------------- album art ----------------
std::map<std::string, Texture> gArt;
std::map<std::string, bool> gArtPending;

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

// A light blur so the cover still reads as the cover but text on it stays clear.
Texture softened(Texture t) {
    if (!t) return t;
    Texture b = blurTexture(t, 1, 2);
    freeTexture(t);
    return b;
}

const Texture* art(const std::string& url) {
    if (url.empty()) return nullptr;
    if (auto it = gArt.find(url); it != gArt.end()) return it->second ? &it->second : nullptr;
    if (url.starts_with("file://")) {
        gArt[url] = softened(loadImage(urlDecode(url.substr(7)), 640));
        return art(url);
    }
    if ((url.starts_with("http://") || url.starts_with("https://")) && !gArtPending[url]) {
        gArtPending[url] = true;
        // Same cache file the shell uses, so it's usually already there.
        const std::string dir = homePath(".cache/myshell/art");
        std::filesystem::create_directories(dir);
        const std::string file = dir + "/" + std::to_string(std::hash<std::string>{}(url));
        auto done = [url, file](std::string) {
            gArt[url] = softened(loadImage(file, 640));
            redrawAll();
        };
        if (access(file.c_str(), R_OK) == 0) done("");
        else sys::run({"curl", "-sf", "--max-time", "10", "-o", file, url}, done);
    }
    return nullptr;
}

// ---------------- drawing (shared by both surface kinds) ----------------
// Each typed character shows as an M3 shape, cycling like end4's lock screen.
constexpr kit::ShapeDef kCharShapes[] = {kit::kClover, kit::kGem, kit::kSun, kit::kPentagon,
                                         kit::kFlower, kit::kScallop6, kit::kCookie};
std::vector<double> gCharTimes;  // when each password character appeared
std::vector<uint32_t> gCharSeeds; // random shape / colour per character

uint32_t nextSeed() {
    static uint32_t x = uint32_t(kit::nowMs()) | 1;
    x ^= x << 13, x ^= x >> 17, x ^= x << 5; // xorshift
    return x;
}

// Back-out easing: grows past full size, then settles.
float overshoot(float t) {
    const float c = 1.9f;
    t -= 1;
    return 1 + (c + 1) * t * t * t + c * t * t;
}

struct View {
    kit::Hits hits;

    // Returns true while something is animating.
    bool paint(Painter& p, float w, float h, const Texture* desktop) {
        const auto& th = Theme::get();
        const float s = h / 720.f;
        const double now = kit::nowMs();
        bool busy = false;
        hits.clear();
        p.clear(th.surface);
        p.image(g.background, 0, 0, w, h, 0, 1, true);
        // Tint with the scheme instead of plain black, so the screen carries the wallpaper's colours.
        p.rect(0, 0, w, h, 0, th.primaryContainer.mix(Color{0, 0, 0, 1}, 0.45f).alpha(0.42f));

        // clock, nudged up to leave room for the media card
        {
            const float size = 270 * s;
            const TextStyle hrs{Font::Rounded, size, 900, th.primary, -10 * s};
            const TextStyle min{Font::Rounded, size, 900, th.tertiary, -10 * s}; // same face and weight as the hours
            const float b1 = 36 * s + 0.73f * size;
            text::drawBaseline(p, fmt("%H"), 96 * s, b1, hrs);
            text::drawBaseline(p, fmt("%M"), 96 * s, b1 + 0.8f * size, min);
        }

        // date + battery: an upside-down right-angle triangle of text
        {
            const auto& st = sys::stats();
            std::string bat = st.battery < 0 ? "On AC power"
                              : "Battery " + std::to_string(st.battery) + "%" + (st.charging ? " · charging" : "");
            struct Line { std::string text; float size, weight; Color c; };
            Line lines[] = {
                {fmt("%A"), 76, 900, th.onSurface},
                {fmt("%-d %B"), 46, 700, th.primary},
            };
            float y = 60 * s, prevW = 1e9f;
            const float right = w - 96 * s;
            for (auto& l : lines) {
                TextStyle ts{Font::Rounded, l.size * s, l.weight, l.c};
                float tw = text::width(l.text, ts);
                while (tw >= prevW && ts.size > 8 * s) {
                    ts.size *= 0.94f;
                    tw = text::width(l.text, ts);
                }
                std::string str = l.text;
                if (tw >= prevW) str = text::elide(l.text, ts, prevW - 1), tw = text::width(str, ts);
                text::drawBaseline(p, str, right - tw, y + 0.8f * ts.size, ts);
                y += ts.size * 1.05f + 8 * s;
                prevW = tw;
            }
            // battery as a tonal chip under the date
            const TextStyle bt{Font::Rounded, 17 * s, 700, th.onTertiaryContainer};
            const float chipH = 40 * s, tw = text::width(bat, bt);
            const float chipW = 16 * s + 22 * s + 8 * s + tw + 18 * s;
            const float chx = right - chipW, chy = y + 6 * s;
            p.rect(chx, chy, chipW, chipH, chipH / 2, th.tertiaryContainer.alpha(0.9f));
            const char* icon = st.charging ? "battery_charging_full" : st.battery < 0 ? "power" : st.battery < 20 ? "battery_alert"
                               : st.battery < 60 ? "battery_4_bar" : "battery_full";
            text::icon(p, icon, chx + 16 * s + 11 * s, chy + chipH / 2, 22 * s, th.onTertiaryContainer, 1, 500);
            text::drawBaseline(p, bat, chx + 16 * s + 22 * s + 8 * s, chy + chipH / 2 + text::capHeight(bt) / 2, bt);
        }

        // bottom row: a large media card filled with the album art, then a compact password pill
        const auto& m = dbus::media();
        const bool showMedia = m.present;
        const float cardW = 540 * s, cardH = 156 * s, pillH = 60 * s, passW = 300 * s;
        // The card lines up with the clock and the pill with the date, so both sit
        // the same distance from their edge of the screen. Without media the pill is centred.
        float x = showMedia ? 96 * s : (w - passW) / 2;
        const float bottom = h - 48 * s;
        if (showMedia) {
            const float y = bottom - cardH, r = 28 * s;
            const Color white{1, 1, 1, 1};
            if (const Texture* t = art(m.artUrl)) {
                p.image(*t, x, y, cardW, cardH, r, 1, true);
                p.rect(x, y, cardW, cardH, r, Color{0, 0, 0, 0.45f}); // keeps the text readable
            } else {
                p.rect(x, y, cardW, cardH, r, th.primaryContainer.mix(Color{0, 0, 0, 1}, 0.35f));
                text::icon(p, "music_note", x + cardW - 70 * s, y + 62 * s, 64 * s, white.alpha(0.18f), 1, 400);
            }
            const float pad = 26 * s, tw = cardW - 2 * pad;
            const TextStyle label{Font::Rounded, 11 * s, 800, white.alpha(0.7f), 2.5f * s};
            const TextStyle title{Font::Rounded, 26 * s, 800, white};
            const TextStyle artist{Font::Rounded, 16 * s, 600, white.alpha(0.8f)};
            text::drawBaseline(p, m.playing ? "NOW PLAYING" : "PAUSED", x + pad, y + 32 * s, label);
            text::drawBaseline(p, text::elide(m.title, title, tw), x + pad, y + 66 * s, title);
            text::drawBaseline(p, text::elide(m.artist, artist, tw), x + pad, y + 90 * s, artist);
            // progress + controls along the bottom
            const float cy = y + cardH - 34 * s;
            const float ctlW = 40 * s + 4 * s + 48 * s + 4 * s + 40 * s;
            const float ctlX = x + cardW - pad - ctlW + 6 * s;
            const float barW = ctlX - 16 * s - (x + pad);
            p.rect(x + pad, cy - 2 * s, barW, 4 * s, 2 * s, white.alpha(0.25f));
            if (m.lengthUs > 0) {
                const float f = std::clamp(float(m.positionUs) / float(m.lengthUs), 0.f, 1.f);
                p.rect(x + pad, cy - 2 * s, std::max(4 * s, barW * f), 4 * s, 2 * s, th.primary);
            }
            float bx = ctlX;
            auto plain = [&](int id, const char* icon, std::function<void()> fn) {
                const float b = 40 * s;
                if (hits.hovered == id) p.circle(bx + b / 2, cy, b / 2, white.alpha(0.15f));
                text::icon(p, icon, bx + b / 2, cy, 24 * s, white, 1, 500);
                hits.add(id, bx, cy - b / 2, b, b, std::move(fn));
                bx += b + 4 * s;
            };
            plain(1, "skip_previous", [] { dbus::mediaPrevious(); });
            {
                const float b = 48 * s;
                Color bg = th.primary;
                if (hits.hovered == 2) bg = bg.mix(th.onPrimary, 0.1f);
                p.rect(bx, cy - b / 2, b, b, (m.playing ? 16 : 24) * s, bg);
                text::icon(p, m.playing ? "pause" : "play_arrow", bx + b / 2, cy, 26 * s, th.onPrimary, 1, 500);
                hits.add(2, bx, cy - b / 2, b, b, [] { dbus::mediaPlayPause(); });
                bx += b + 4 * s;
            }
            plain(3, "skip_next", [] { dbus::mediaNext(); });
            x = w - 96 * s - passW;
        }

        // password pill, sitting on the same baseline as the card
        {
            const bool failed = g.failedAt > 0 && now - g.failedAt < 3000;
            // a short shake when the password was wrong
            float shake = 0;
            if (failed && now - g.failedAt < 420) {
                const float t = float(now - g.failedAt) / 420;
                shake = 10 * s * std::sin(t * 30) * (1 - t);
                busy = true;
            }
            const float y = bottom - pillH;
            x += shake;
            p.rect(x, y, passW, pillH, pillH / 2, th.primaryContainer.alpha(0.8f));
            const float fx = x + 6 * s, fy = y + 6 * s, fw = passW - 12 * s, fh = pillH - 12 * s;
            p.rect(fx, fy, fw, fh, fh / 2, th.surfaceContainerLowest.alpha(0.85f));
            const float cy = fy + fh / 2;
            const TextStyle ph{Font::Rounded, 14 * s, 600, failed ? th.error : th.onSurfaceVariant};

            size_t chars = 0;
            for (unsigned char c : g.password) chars += (c & 0xC0) != 0x80;
            if (gCharTimes.size() > chars) gCharTimes.resize(chars), gCharSeeds.resize(chars);
            while (gCharTimes.size() < chars) gCharTimes.push_back(now), gCharSeeds.push_back(nextSeed());

            if (g.checking && chars == 0) {
                text::drawBaseline(p, "Checking…", fx + 20 * s, cy + text::capHeight(ph) / 2, ph);
            } else if (chars == 0) {
                text::drawBaseline(p, failed ? "Wrong password" : "Password", fx + 20 * s, cy + text::capHeight(ph) / 2, ph);
            } else {
                // A random shape and colour per character from the wallpaper's scheme.
                const Color white{1, 1, 1, 1};
                const Color palette[] = {th.primary, th.tertiary, th.secondary, th.primary.mix(th.tertiary, 0.5f),
                                         th.tertiary.mix(white, 0.3f), th.primary.mix(white, 0.35f),
                                         th.onPrimaryContainer, th.onTertiaryContainer};
                const float step = 22 * s, size = 18 * s;
                const size_t fit = size_t(std::max(1.f, (fw - 20 * s - 50 * s) / step));
                const size_t first = chars > fit ? chars - fit : 0; // newest characters stay visible
                for (size_t i = first; i < chars; ++i) {
                    const float t = std::clamp(float(now - gCharTimes[i]) / 380.f, 0.f, 1.f);
                    if (t < 1) busy = true;
                    const uint32_t seed = gCharSeeds[i];
                    // grow in from nothing with a little overshoot while turning into place
                    const float sz = size * std::max(0.f, overshoot(t));
                    const float rot = (seed & 1 ? 1 : -1) * 1.4f * (1 - kit::emphasized(t));
                    const float cx = fx + 20 * s + size / 2 + (i - first) * step;
                    Color c = palette[(seed >> 8) % std::size(palette)];
                    if (g.checking) c = c.mix(th.onSurfaceVariant, 0.6f);
                    if (sz > 0.5f)
                        kit::shape(p, cx - sz / 2, cy - sz / 2, sz, kCharShapes[(seed >> 16) % std::size(kCharShapes)],
                                   c.alpha(std::min(1.f, t * 4)), rot);
                }
            }
            const float b = 38 * s, bx = fx + fw - 5 * s - b;
            Color bg = th.primary;
            if (hits.hovered == 4) bg = bg.mix(th.onPrimary, 0.1f);
            p.circle(bx + b / 2, cy, b / 2, bg);
            text::icon(p, g.checking ? "hourglass_top" : "arrow_forward", bx + b / 2, cy, 20 * s, th.onPrimary, 1, 600);
            hits.add(4, bx, cy - b / 2, b, b, [] {
                if (!g.password.empty()) authenticate();
            });
        }
        // log out / power off, right-aligned above the password pill
        {
            const float b = 48 * s, rowY = bottom - pillH - 16 * s - b, right = w - 96 * s;
            struct Btn { int id; float x; const char* icon; const char* confirm; };
            const Btn btns[] = {
                {7, right - b, "power_settings_new", "Click again to power off"},
                {6, right - 2 * b - 12 * s, "logout", "Click again to log out"},
            };
            for (const auto& bt : btns) {
                const bool armed = g.armed == bt.id && now - g.armedAt < 3000;
                const float cy = rowY + b / 2;
                Color fg = th.onPrimaryContainer;
                if (armed) {
                    kit::shape(p, bt.x, rowY, b, kit::kSun, th.error, kit::spin());
                    fg = th.surface;
                    busy = true;
                    const TextStyle note{Font::Rounded, 15 * s, 700, th.error};
                    const float nw = text::width(bt.confirm, note);
                    text::drawBaseline(p, bt.confirm, right - 2 * b - 12 * s - 18 * s - nw,
                                       cy + text::capHeight(note) / 2, note);
                } else {
                    Color bg = th.primaryContainer.alpha(0.8f);
                    if (hits.hovered == bt.id) bg = th.primaryContainer.mix(th.onPrimaryContainer, 0.15f);
                    p.circle(bt.x + b / 2, cy, b / 2, bg);
                }
                text::icon(p, bt.icon, bt.x + b / 2, cy, 22 * s, fg, 1, 500);
                const int id = bt.id;
                hits.add(id, bt.x, rowY, b, b, [id] {
                    if (g.armed == id && kit::nowMs() - g.armedAt < 3000) {
                        g.armed = 0;
                        if (g.preview) fprintf(stderr, "myshell lock: preview, not %s\n", id == 7 ? "powering off" : "logging out");
                        else if (id == 7) sys::spawn("systemctl poweroff");
                        else sys::spawn("hyprctl dispatch 'hl.dsp.exit()'");
                    } else {
                        g.armed = id;
                        g.armedAt = kit::nowMs();
                        Loop::get().addTimer(3050, false, redrawAll);
                    }
                    redrawAll();
                });
            }
        }

        // exit transition: the entrance played backwards, then unlock
        if (g.leaving) {
            const float t = std::clamp(float(now - g.leaveStart) / (g.transition == 5 ? 1000.f : 800.f), 0.f, 1.f);
            if (desktop) drawReveal(p, *desktop, w, h, 1 - t);
            if (t < 1) busy = true;
            else {
                static bool done = false;
                if (!done) done = true, Loop::get().defer(unlockAndQuit);
            }
            return busy;
        }

        // entrance transition over everything
        if (desktop) {
            if (g.revealStart == 0) g.revealStart = now;
            const float t = std::clamp(float(now - g.revealStart) / (g.transition == 5 ? 1150.f : 950.f), 0.f, 1.f);
            if (t < 1) {
                drawReveal(p, *desktop, w, h, t);
                busy = true;
            }
        }
        return busy;
    }

    void key(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) {
        if (g.checking || g.leaving) return;
        switch (sym) {
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (!g.password.empty()) authenticate();
            break;
        case XKB_KEY_BackSpace:
            while (!g.password.empty() && (g.password.back() & 0xC0) == 0x80) g.password.pop_back();
            if (!g.password.empty()) g.password.pop_back();
            break;
        case XKB_KEY_Escape:
            if (g.armed) { g.armed = 0; break; }
            if (g.preview && g.password.empty()) { beginUnlock(); return; } // preview: show the exit
            g.password.clear();
            break;
        default:
            if ((mods & 1) && (sym == XKB_KEY_u || sym == XKB_KEY_U)) g.password.clear();
            else if (!(mods & 1) && !utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 0x20 && utf8[0] != 0x7f)
                g.password += utf8;
        }
        g.failedAt = 0;
        redrawAll();
    }
};

// ---------------- surfaces ----------------
class LockSurface : public Surface {
public:
    LockSurface(Output* o) : out_(o) {
        createSurface();
        ls_ = ext_session_lock_v1_get_lock_surface(g.lock, surface_, o->output);
        static const ext_session_lock_surface_v1_listener l = {onConfigure};
        ext_session_lock_surface_v1_add_listener(ls_, &l, this);
    }
    ~LockSurface() override {
        if (ls_) ext_session_lock_surface_v1_destroy(ls_);
    }
    Output* output() const { return out_; }
    void paint(Painter& p) override { animate(view.paint(p, float(width()), float(height()), desktopFor(out_))); }
    void pointerMotion(double x, double y) override { if (view.hits.move(x, y)) redraw(); }
    void pointerButton(uint32_t b, bool pressed) override {
        if (pressed && b == BTN_LEFT && !g.leaving) view.hits.click(App::get().px, App::get().py);
    }
    void key(xkb_keysym_t s, const std::string& u, uint32_t m) override { view.key(s, u, m); }
    View view;

private:
    static void onConfigure(void* d, ext_session_lock_surface_v1* ls, uint32_t serial, uint32_t w, uint32_t h) {
        auto* self = static_cast<LockSurface*>(d);
        ext_session_lock_surface_v1_ack_configure(ls, serial);
        self->resize(int(w), int(h), self->out_->scale);
    }
    Output* out_;
    ext_session_lock_surface_v1* ls_ = nullptr;
};

class PreviewSurface : public LayerSurface {
public:
    explicit PreviewSurface(Output* o) : LayerSurface([&] {
        LayerConfig c;
        c.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        c.anchor = 15;
        c.exclusive = -1;
        c.keyboard = 1;
        c.ns = "myshell-lock-preview";
        c.output = o;
        return c;
    }()), out_(o) {}
    Output* output() const { return out_; }
    void paint(Painter& p) override { animate(view.paint(p, float(width()), float(height()), desktopFor(out_))); }
    void pointerMotion(double x, double y) override { if (view.hits.move(x, y)) redraw(); }
    void pointerButton(uint32_t b, bool pressed) override {
        if (pressed && b == BTN_LEFT && !g.leaving) view.hits.click(App::get().px, App::get().py);
    }
    void key(xkb_keysym_t s, const std::string& u, uint32_t m) override { view.key(s, u, m); }
    View view;

private:
    Output* out_;
};

std::vector<std::unique_ptr<Surface>> gSurfaces;

void redrawAll() {
    for (auto& s : gSurfaces) s->redraw();
}

void addOutput(Output* o) {
    if (g.preview) {
        auto s = std::make_unique<PreviewSurface>(o);
        s->show();
        gSurfaces.push_back(std::move(s));
    } else if (g.lock) {
        gSurfaces.push_back(std::make_unique<LockSurface>(o));
    }
}

void removeOutput(Output* o) {
    std::erase_if(gSurfaces, [o](auto& s) {
        if (auto* l = dynamic_cast<LockSurface*>(s.get())) return l->output() == o;
        if (auto* l = dynamic_cast<PreviewSurface*>(s.get())) return l->output() == o;
        return false;
    });
}

} // namespace

int runLock(bool preview) {
    g.preview = preview;
    auto& app = App::get();
    if (!app.connect()) {
        fprintf(stderr, "myshell lock: cannot connect to Wayland\n");
        return 1;
    }
    // Snapshot the desktop for the entrance transition, then lock straight away.
    captureDesktops();
    g.transition = int(kit::nowMs()) % 6;
    g.variant = int(kit::nowMs() / 7) % 4;
    if (const char* t = getenv("MYSHELL_LOCK_TRANSITION"); preview && t) g.transition = atoi(t) % 6; // testing
    if (!preview) {
        if (!app.lockManager()) {
            fprintf(stderr, "myshell lock: compositor has no ext-session-lock-v1\n");
            return 1;
        }
        // Lock first, then load everything else.
        g.lock = ext_session_lock_manager_v1_lock(app.lockManager());
        static const ext_session_lock_v1_listener l = {
            [](void*, ext_session_lock_v1*) { g.locked = true; },
            [](void*, ext_session_lock_v1* lk) {
                // Refused (another locker is active) or the compositor ended it.
                if (!g.locked) fprintf(stderr, "myshell lock: lock refused\n");
                ext_session_lock_v1_destroy(lk);
                g.lock = nullptr;
                Loop::get().quit();
            },
        };
        ext_session_lock_v1_add_listener(g.lock, &l, nullptr);
        wl_display_flush(app.display());
    }

    text::init();
    loadDesktops();
    Config::get().load();
    Theme::get().load(Config::get().wallpaper);
    {
        Texture wp = loadImage(Config::get().wallpaper, 1600);
        if (wp) {
            g.background = blurTexture(wp, 4, 3);
            freeTexture(wp);
        }
    }

    g.eventFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    Loop::get().addFd(g.eventFd, POLLIN, [](short) { onAuthResult(); });

    dbus::start(redrawAll, false);
    sys::start(10000, redrawAll);
    // clock, media progress
    Loop::get().addTimer(1000, true, [] {
        if (dbus::media().playing) dbus::mediaPollPosition();
        redrawAll();
    });

    for (Output* o : app.outputs()) addOutput(o);
    // Testing aid: in preview, MYSHELL_LOCK_AUTOEXIT=<ms> plays the exit by itself.
    if (const char* ms = getenv("MYSHELL_LOCK_AUTOEXIT"); preview && ms)
        Loop::get().addTimer(atoi(ms), false, [] { beginUnlock(); });
    app.onOutputAdded = addOutput;
    app.onOutputRemoved = removeOutput;

    Loop::get().run();
    gSurfaces.clear();
    // If the loop stopped without a successful unlock (for example the
    // connection dropped), the lock stays held: never unlock here.
    wl_display_flush(app.display());
    // Exit 1 if we held the lock and never unlocked, so `myshell lock || hyprlock`
    // hands the still-locked session to hyprlock instead of leaving it stuck.
    return (g.locked && !g.unlocked && !preview) ? 1 : 0;
}

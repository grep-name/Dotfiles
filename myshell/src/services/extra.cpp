#include "extra.hpp"

#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <memory>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include "../core/loop.hpp"
#include "sys.hpp"

namespace fs = std::filesystem;

static std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ---------------- weather ----------------
namespace weather {
namespace {
Now gNow;
std::function<void()> gChanged;

std::string iconFor(const std::string& cond) {
    const std::string c = lower(cond);
    if (c.find("thunder") != std::string::npos) return "thunderstorm";
    if (c.find("snow") != std::string::npos || c.find("sleet") != std::string::npos) return "weather_snowy";
    if (c.find("rain") != std::string::npos || c.find("drizzle") != std::string::npos || c.find("shower") != std::string::npos)
        return "rainy";
    if (c.find("fog") != std::string::npos || c.find("mist") != std::string::npos || c.find("haze") != std::string::npos)
        return "foggy";
    if (c.find("partly") != std::string::npos) return "partly_cloudy_day";
    if (c.find("cloud") != std::string::npos || c.find("overcast") != std::string::npos) return "cloud";
    return "clear_day";
}

void fetch() {
    sys::run({"curl", "-sf", "--max-time", "10", "https://wttr.in/?format=%t|%C"}, [](std::string out) {
        const auto bar = out.find('|');
        if (bar == std::string::npos || out.size() > 200) return;
        std::string t = out.substr(0, bar);
        if (!t.empty() && t[0] == '+') t.erase(0, 1);
        std::string cond = out.substr(bar + 1);
        while (!cond.empty() && std::isspace(static_cast<unsigned char>(cond.back()))) cond.pop_back();
        gNow = {true, t, iconFor(cond)};
        if (gChanged) gChanged();
    });
}
} // namespace

const Now& now() { return gNow; }
void start(std::function<void()> onChange) {
    gChanged = std::move(onChange);
    fetch();
    Loop::get().addTimer(30 * 60 * 1000, true, fetch);
}
} // namespace weather

// ---------------- apps ----------------
namespace apps {
namespace {
std::vector<App> gApps;
bool gLoaded = false;

std::vector<std::string> dataDirs() {
    std::vector<std::string> out;
    const char* home = std::getenv("XDG_DATA_HOME");
    out.push_back(home && *home ? home : std::string(std::getenv("HOME") ? std::getenv("HOME") : "") + "/.local/share");
    const char* dirs = std::getenv("XDG_DATA_DIRS");
    std::stringstream ss(dirs && *dirs ? dirs : "/usr/local/share:/usr/share");
    for (std::string d; std::getline(ss, d, ':');)
        if (!d.empty()) out.push_back(d);
    return out;
}

std::string cleanExec(const std::string& exec) {
    std::string out;
    for (size_t i = 0; i < exec.size(); ++i) {
        if (exec[i] == '%' && i + 1 < exec.size()) {
            if (exec[i + 1] == '%') out += '%';
            ++i;
            continue;
        }
        out += exec[i];
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}
} // namespace

void reload() {
    gApps.clear();
    std::set<std::string> seen; // desktop file ids; earlier dirs win
    for (const auto& dir : dataDirs()) {
        std::error_code ec;
        const fs::path appDir = fs::path(dir) / "applications";
        for (auto it = fs::recursive_directory_iterator(appDir, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (it->path().extension() != ".desktop") continue;
            std::string id = fs::relative(it->path(), appDir, ec).string();
            std::replace(id.begin(), id.end(), '/', '-');
            if (!seen.insert(id).second) continue;
            std::ifstream f(it->path());
            App a;
            bool inEntry = false, hidden = false, isApp = true;
            for (std::string line; std::getline(f, line);) {
                if (line.starts_with('[')) { inEntry = line == "[Desktop Entry]"; continue; }
                if (!inEntry) continue;
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                if (k == "Name") a.name = v;
                else if (k == "Exec") a.exec = cleanExec(v);
                else if (k == "Icon") a.icon = v;
                else if (k == "Keywords" || k == "GenericName") a.keywords += " " + v;
                else if (k == "Terminal") a.terminal = v == "true";
                else if (k == "StartupWMClass") a.wmClass = v;
                else if ((k == "NoDisplay" || k == "Hidden") && v == "true") hidden = true;
                else if (k == "Type") isApp = v == "Application";
            }
            a.id = id.substr(0, id.size() - 8); // drop ".desktop"
            if (!hidden && isApp && !a.name.empty() && !a.exec.empty()) gApps.push_back(std::move(a));
        }
    }
    std::sort(gApps.begin(), gApps.end(), [](auto& a, auto& b) { return lower(a.name) < lower(b.name); });
    gLoaded = true;
}

const std::vector<App>& all() {
    if (!gLoaded) reload();
    return gApps;
}

std::vector<const App*> search(const std::string& query, size_t max) {
    const std::string q = lower(query);
    std::vector<std::pair<int, const App*>> scored;
    for (const auto& a : all()) {
        const std::string n = lower(a.name);
        int score = -1;
        if (n.starts_with(q)) score = 0;
        else if (n.find(" " + q) != std::string::npos) score = 1;
        else if (n.find(q) != std::string::npos) score = 2;
        else if (lower(a.keywords).find(q) != std::string::npos || lower(a.exec).starts_with(q)) score = 3;
        if (score >= 0) scored.push_back({score, &a});
    }
    std::stable_sort(scored.begin(), scored.end(), [](auto& x, auto& y) { return x.first < y.first; });
    std::vector<const App*> out;
    for (auto& [s, a] : scored) {
        if (out.size() >= max) break;
        out.push_back(a);
    }
    return out;
}

std::string iconForClass(const std::string& cls) {
    const std::string c = lower(cls);
    for (int pass = 0; pass < 4; ++pass)
        for (const auto& a : all()) {
            if (a.icon.empty()) continue;
            const std::string id = lower(a.id);
            const bool hit = pass == 0   ? lower(a.wmClass) == c
                             : pass == 1 ? id == c
                             : pass == 2 ? id.ends_with("." + c) || id.ends_with("-" + c)
                                         : lower(a.name) == c;
            if (hit) return a.icon;
        }
    return c;
}

void launch(const App& a) {
    sys::spawn(a.terminal ? "kitty -1 " + a.exec : a.exec);
}
} // namespace apps

// ---------------- toggles ----------------
namespace toggles {
namespace {
State gState;
std::function<void()> gChanged;
void changed() { if (gChanged) gChanged(); }
} // namespace

std::function<void(bool)> awakeHandler;

const State& state() { return gState; }

void refreshMic() {
    sys::run({"wpctl", "get-volume", "@DEFAULT_AUDIO_SOURCE@"}, [](std::string out) {
        gState.micMuted = out.find("MUTED") != std::string::npos;
        changed();
    });
}

void start(std::function<void()> onChange) {
    gChanged = std::move(onChange);
    refreshMic();
    sys::run({"hyprctl", "hyprsunset", "temperature"}, [](std::string out) {
        const int t = std::atoi(out.c_str());
        gState.nightLight = t > 0 && t < 6000;
        changed();
    });
    sys::run({"rfkill", "list"}, [](std::string out) {
        // Airplane mode: every radio soft-blocked.
        const bool any = out.find("Soft blocked") != std::string::npos;
        gState.airplane = any && out.find("Soft blocked: no") == std::string::npos;
        changed();
    });
    sys::run({"gsettings", "get", "org.gnome.desktop.interface", "color-scheme"}, [](std::string out) {
        gState.darkMode = out.find("dark") != std::string::npos;
        changed();
    });
}

void setAwake(bool on) {
    gState.awake = on;
    if (awakeHandler) awakeHandler(on);
    changed();
}
void setNightLight(bool on) {
    gState.nightLight = on;
    if (on) sys::run({"hyprctl", "hyprsunset", "temperature", "4500"});
    else sys::run({"hyprctl", "hyprsunset", "identity"});
    changed();
}
void setAirplane(bool on) {
    gState.airplane = on;
    sys::run({"rfkill", on ? "block" : "unblock", "all"});
    changed();
}
void setMicMuted(bool on) {
    gState.micMuted = on;
    sys::run({"wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", on ? "1" : "0"});
    changed();
}
void setDarkMode(bool on) {
    gState.darkMode = on;
    sys::run({"gsettings", "set", "org.gnome.desktop.interface", "color-scheme", on ? "prefer-dark" : "default"});
    changed();
}
} // namespace toggles

// ---------------- streaming child processes ----------------
namespace {

// Runs argv with its stdout as lines, restarting it if it exits.
void stream(std::vector<std::string> argv, std::function<void(const std::string&)> onLine) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) return;
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], 1);
        std::vector<char*> args;
        for (auto& a : argv) args.push_back(a.data());
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    close(fds[1]);
    auto buf = std::make_shared<std::string>();
    auto id = std::make_shared<int>(0);
    *id = Loop::get().addFd(fds[0], POLLIN, [fd = fds[0], pid, buf, id, argv, onLine](short) {
        char chunk[4096];
        const ssize_t n = read(fd, chunk, sizeof chunk);
        if (n <= 0) {
            Loop::get().removeFd(*id);
            close(fd);
            waitpid(pid, nullptr, 0);
            Loop::get().addTimer(5000, false, [argv, onLine] { stream(argv, onLine); });
            return;
        }
        buf->append(chunk, size_t(n));
        for (size_t e; (e = buf->find('\n')) != std::string::npos;) {
            onLine(buf->substr(0, e));
            buf->erase(0, e + 1);
        }
    });
}
} // namespace

namespace audio {
namespace {
Sink gSink;
std::function<void()> gChanged;
int gDebounce = 0;
void query(bool notify) {
    sys::run({"wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@"}, [notify](std::string out) {
        float v = 0;
        if (std::sscanf(out.c_str(), "Volume: %f", &v) != 1) return;
        const bool muted = out.find("MUTED") != std::string::npos;
        const bool diff = !gSink.valid || std::abs(v - gSink.volume) > 0.001f || muted != gSink.muted;
        gSink = {v, muted, true};
        if (notify && diff && gChanged) gChanged();
    });
}
} // namespace
const Sink& sink() { return gSink; }
void start(std::function<void()> onChange) {
    gChanged = std::move(onChange);
    query(false);
    stream({"pactl", "subscribe"}, [](const std::string& line) {
        if (line.find("on sink #") == std::string::npos && line.find("on server") == std::string::npos) return;
        if (gDebounce) return;
        gDebounce = Loop::get().addTimer(30, false, [] { gDebounce = 0; query(true); });
    });
}
void change(int percent) {
    const std::string amt = std::to_string(std::abs(percent)) + (percent > 0 ? "%+" : "%-");
    sys::run({"wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SINK@", amt}, [](std::string) { query(true); });
}
void toggleMute() {
    sys::run({"wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"}, [](std::string) { query(true); });
}
} // namespace audio

namespace backlight {
namespace {
std::string gDir;
float gValue = -1;
std::function<void()> gChanged;
int readInt(const std::string& f) {
    std::ifstream in(f);
    int v = -1;
    in >> v;
    return v;
}
void read(bool notify) {
    const int cur = readInt(gDir + "/brightness"), max = readInt(gDir + "/max_brightness");
    if (cur < 0 || max <= 0) return;
    const float v = float(cur) / float(max);
    const bool diff = std::abs(v - gValue) > 0.001f;
    gValue = v;
    if (notify && diff && gChanged) gChanged();
}
} // namespace
float value() { return gValue; }
void start(std::function<void()> onChange) {
    gChanged = std::move(onChange);
    std::error_code ec;
    for (auto& e : fs::directory_iterator("/sys/class/backlight", ec)) { gDir = e.path().string(); break; }
    if (gDir.empty()) return;
    read(false);
    const int in = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (in < 0) return;
    inotify_add_watch(in, (gDir + "/brightness").c_str(), IN_MODIFY);
    Loop::get().addFd(in, POLLIN, [in](short) {
        char buf[512];
        while (::read(in, buf, sizeof buf) > 0) {}
        read(true);
    });
}
void change(int percent) {
    const std::string amt = std::to_string(std::abs(percent)) + (percent > 0 ? "%+" : "%-");
    sys::run({"brightnessctl", "-q", "s", amt}, [](std::string) { read(true); });
}
} // namespace backlight

// ---------------- wifi ----------------
namespace wifi {
namespace {
std::vector<Net> gNets;
std::map<std::string, std::string> gStatus;
std::function<void()> gChanged;
bool gScanning = false;
void changed() { if (gChanged) gChanged(); }

// nmcli -t escapes ':' as '\:'.
std::vector<std::string> splitTerse(const std::string& line) {
    std::vector<std::string> f(1);
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\\' && i + 1 < line.size()) f.back() += line[++i];
        else if (line[i] == ':') f.emplace_back();
        else f.back() += line[i];
    }
    return f;
}
} // namespace

const std::vector<Net>& networks() { return gNets; }
bool scanning() { return gScanning; }
std::string status(const std::string& ssid) {
    auto it = gStatus.find(ssid);
    return it == gStatus.end() ? "" : it->second;
}
void start(std::function<void()> onChange) { gChanged = std::move(onChange); }

void scan() {
    if (gScanning) return;
    gScanning = true;
    changed();
    sys::run({"nmcli", "-t", "-f", "NAME,TYPE", "connection", "show"}, [](std::string saved) {
        auto known = std::make_shared<std::set<std::string>>();
        std::istringstream ss(saved);
        for (std::string l; std::getline(ss, l);) {
            auto f = splitTerse(l);
            if (f.size() >= 2 && f[1] == "802-11-wireless") known->insert(f[0]);
        }
        sys::run({"nmcli", "-t", "-f", "IN-USE,SSID,SIGNAL,SECURITY", "device", "wifi", "list", "--rescan", "no"},
                 [known](std::string out) {
                     std::map<std::string, Net> best;
                     std::istringstream ls(out);
                     for (std::string l; std::getline(ls, l);) {
                         auto f = splitTerse(l);
                         if (f.size() < 4 || f[1].empty()) continue;
                         Net n{f[1], std::atoi(f[2].c_str()), !f[3].empty() && f[3] != "--", f[0] == "*",
                               known->count(f[1]) > 0};
                         auto& b = best[n.ssid];
                         if (b.ssid.empty() || n.active || (!b.active && n.signal > b.signal)) b = n;
                     }
                     gNets.clear();
                     for (auto& [k, n] : best) gNets.push_back(n);
                     std::sort(gNets.begin(), gNets.end(), [](auto& a, auto& b) {
                         if (a.active != b.active) return a.active;
                         if (a.known != b.known) return a.known;
                         return a.signal > b.signal;
                     });
                     gScanning = false;
                     changed();
                 });
    });
}

void rescan() {
    scan(); // show what NetworkManager already knows right away
    sys::run({"nmcli", "device", "wifi", "rescan"}, [](std::string) {
        Loop::get().addTimer(3000, false, [] { scan(); });
    });
}

void connect(const std::string& ssid, const std::string& password) {
    gStatus[ssid] = "Connecting…";
    changed();
    auto done = [ssid](std::string out) {
        if (out.find("success") != std::string::npos) gStatus.erase(ssid);
        else gStatus[ssid] = "Couldn't connect";
        scan();
    };
    const Net* net = nullptr;
    for (auto& n : gNets)
        if (n.ssid == ssid) net = &n;
    if (password.empty() || (net && net->known)) {
        if (net && net->known) sys::run({"nmcli", "connection", "up", "id", ssid}, done);
        else sys::run({"nmcli", "device", "wifi", "connect", ssid}, done);
        return;
    }
    // New secured network: make a profile, then bring it up with the key in a
    // private file so the password never appears on a command line.
    const char* rt = std::getenv("XDG_RUNTIME_DIR");
    const std::string file = std::string(rt ? rt : "/tmp") + "/myshell-psk";
    {
        const int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) { gStatus[ssid] = "Couldn't connect"; changed(); return; }
        const std::string line = "802-11-wireless-security.psk:" + password + "\n";
        (void)!write(fd, line.data(), line.size());
        close(fd);
    }
    sys::run({"nmcli", "connection", "add", "type", "wifi", "ifname", "*", "con-name", ssid, "ssid", ssid,
              "wifi-sec.key-mgmt", "wpa-psk", "wifi-sec.psk-flags", "0"},
             [ssid, file](std::string) {
                 sys::run({"nmcli", "connection", "up", "id", ssid, "passwd-file", file}, [ssid, file](std::string out) {
                     unlink(file.c_str());
                     if (out.find("success") != std::string::npos) {
                         gStatus.erase(ssid);
                     } else {
                         gStatus[ssid] = "Wrong password?";
                         sys::run({"nmcli", "connection", "delete", "id", ssid}); // don't keep a broken profile
                     }
                     scan();
                 });
             });
}

void disconnect(const std::string& ssid) {
    gStatus[ssid] = "Disconnecting…";
    changed();
    sys::run({"nmcli", "connection", "down", "id", ssid}, [ssid](std::string) {
        gStatus.erase(ssid);
        scan();
    });
}
} // namespace wifi

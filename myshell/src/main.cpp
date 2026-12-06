// myshell: a native Wayland shell (bar, Super panel, wallpaper, lock screen).
//
//   myshell              run the shell
//   myshell lock         lock the session (ext-session-lock-v1 + PAM)
//   myshell lock --preview   show the lock screen without locking (Esc closes)
//   myshell msg panel    toggle the Super panel in the running shell
//   myshell msg media    toggle the media popout under the bar
//   myshell msg volume up|down|mute, brightness up|down   (shows the OSD)
//   myshell msg reload   re-read config and wallpaper colours
//   myshell msg wallpaper <path|next|prev>   switch wallpaper and recolour everything
//   myshell msg wallpapers   toggle the wallpaper picker (~/Pictures)
//   myshell msg cheatsheet   toggle the keyboard-shortcut cheat sheet
//   myshell msg screenshot   pick a region or window to copy as an image

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#include "core/loop.hpp"
#include "core/text.hpp"
#include "core/theme.hpp"
#include "services/dbus.hpp"
#include "services/extra.hpp"
#include "services/hypr.hpp"
#include "services/sys.hpp"
#include "ui/bar.hpp"
#include "ui/cheatsheet.hpp"
#include "ui/screenshot.hpp"
#include "ui/lock.hpp"
#include "ui/osd.hpp"
#include "ui/panel.hpp"
#include "ui/wallpapers.hpp"
#include "ui/shell.hpp"
#include "wl/app.hpp"

namespace {

std::string socketPath() {
    const char* dir = std::getenv("XDG_RUNTIME_DIR");
    return std::string(dir ? dir : "/tmp") + "/myshell.sock";
}

int connectSocket() {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, socketPath().c_str(), sizeof addr.sun_path - 1);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int sendMessage(int argc, char** argv) {
    std::string msg;
    for (int i = 2; i < argc; ++i) msg += (i > 2 ? " " : "") + std::string(argv[i]);
    const int fd = connectSocket();
    if (fd < 0) {
        fprintf(stderr, "myshell is not running\n");
        return 1;
    }
    msg += "\n";
    (void)!write(fd, msg.data(), msg.size());
    close(fd);
    return 0;
}

struct PerOutput {
    Output* output;
    std::unique_ptr<Wallpaper> wallpaper;
    std::unique_ptr<Bar> bar;
    std::unique_ptr<Corner> left, right;
};
std::vector<PerOutput> gOutputs;
std::unique_ptr<Panel> gPanel;
Output* focusedOutput();
std::unique_ptr<Osd> gOsd;
std::unique_ptr<Cheatsheet> gCheatsheet;
std::unique_ptr<WallpaperPicker> gPicker;
std::unique_ptr<Screenshot> gShot;

// Opens (or closes) a modal on the focused monitor, reusing it when it can.
template <class T> void toggleModal(std::unique_ptr<T>& m) {
    if (m && m->visible() && !m->closing()) {
        m->close();
        return;
    }
    Output* o = focusedOutput();
    if (!o) return;
    if (!m || m->output() != o) m = std::make_unique<T>(o);
    m->open();
}

void showOsd(bool volume) {
    if (gOutputs.empty()) return;
    if (!gOsd) gOsd = std::make_unique<Osd>(gOutputs.front().output);
    if (volume) {
        const auto& s = audio::sink();
        gOsd->showValue(s.muted ? "volume_off" : s.volume < 0.34f ? "volume_mute" : s.volume < 0.67f ? "volume_down" : "volume_up",
                        "Volume", s.muted ? 0.f : s.volume);
    } else {
        gOsd->showValue(toggles::state().nightLight ? "routine" : "light_mode", "Brightness", backlight::value());
    }
}

void addOutput(Output* o) {
    PerOutput po{o, std::make_unique<Wallpaper>(o), std::make_unique<Bar>(o), std::make_unique<Corner>(o, false),
                 std::make_unique<Corner>(o, true)};
    po.wallpaper->show();
    po.bar->show();
    po.left->show();
    po.right->show();
    gOutputs.push_back(std::move(po));
}

void removeOutput(Output* o) {
    if (gPanel && gOutputs.size() && gOutputs.front().output == o) gPanel.reset();
    if (gOsd && gOutputs.size() && gOutputs.front().output == o) gOsd.reset();
    if (gCheatsheet && gCheatsheet->output() == o) gCheatsheet.reset();
    if (gPicker && gPicker->output() == o) gPicker.reset();
    if (gShot && gShot->output() == o) gShot.reset();
    std::erase_if(gOutputs, [o](auto& po) { return po.output == o; });
}

Output* focusedOutput() {
    // Hyprland lists the focused monitor in `monitors` with "focused: yes".
    const std::string mons = hypr::request("monitors");
    std::string name;
    size_t pos = 0;
    while ((pos = mons.find("Monitor ", pos)) != std::string::npos) {
        const size_t end = mons.find(' ', pos + 8);
        const std::string n = mons.substr(pos + 8, end - pos - 8);
        const size_t next = mons.find("Monitor ", pos + 8);
        const size_t focus = mons.find("focused: yes", pos);
        if (focus != std::string::npos && (next == std::string::npos || focus < next)) name = n;
        pos += 8;
    }
    for (Output* o : App::get().outputs())
        if (o->name == name) return o;
    return App::get().outputs().empty() ? nullptr : App::get().outputs().front();
}

std::string toHex(Color c) {
    char buf[16];
    snprintf(buf, sizeof buf, "%02x%02x%02x", int(c.r * 255 + 0.5f), int(c.g * 255 + 0.5f), int(c.b * 255 + 0.5f));
    return buf;
}

// Pushes the theme to Hyprland's window borders.
void applyHyprColors() {
    const auto& th = Theme::get();
    sys::run({"hyprctl", "eval",
              "hl.config({ general = { col = { active_border = \"rgba(" + toHex(th.primary) + "59)\", inactive_border = \"rgba(" +
                  toHex(th.outlineVariant) + "33)\" } }, misc = { background_color = \"rgba(" + toHex(th.background) +
                  "ff)\" } })"});
}

std::vector<std::string> listWallpapers() {
    std::vector<std::string> out;
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(homePath("Pictures"), ec)) {
        std::string ext = e.path().extension().string();
        for (auto& ch : ext) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        if (e.is_regular_file() && (ext == ".jpg" || ext == ".jpeg" || ext == ".png")) out.push_back(e.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

void applyWallpaper(std::string path) {
    if (path == "next" || path == "prev") {
        auto list = listWallpapers();
        if (list.empty()) return;
        auto it = std::find(list.begin(), list.end(), Config::get().wallpaper);
        long i = it == list.end() ? -1 : long(it - list.begin());
        i = path == "next" ? (i + 1) % long(list.size()) : (i <= 0 ? long(list.size()) - 1 : i - 1);
        path = list[size_t(i)];
    }
    if (path.starts_with("~/")) path = homePath(path.substr(2));
    if (access(path.c_str(), R_OK) != 0) {
        fprintf(stderr, "myshell: cannot read wallpaper %s\n", path.c_str());
        return;
    }
    auto apply = [path] {
        Config::get().wallpaper = path;
        Config::get().save();
        Theme::get().load(path);
        for (auto& po : gOutputs) po.wallpaper->reload();
        applyHyprColors();
        shell::redrawAll();
    };
    const std::string cache = Theme::cachePath(path);
    if (access(cache.c_str(), R_OK) == 0) {
        apply();
        return;
    }
    // Generate colours off the main loop, then switch.
    sys::run(Theme::matugenArgs(path), [apply, cache](std::string json) {
        if (json.find("\"colors\"") != std::string::npos) std::ofstream(cache) << json;
        apply();
    });
}

void handleCommand(const std::string& cmd) {
    if (cmd == "panel") shell::togglePanel();
    else if (cmd == "wifi") shell::openPanelSheet(2);
    else if (cmd == "bluetooth") shell::openPanelSheet(3);
    else if (cmd == "cheatsheet") toggleModal(gCheatsheet);
    else if (cmd == "wallpapers") toggleModal(gPicker);
    else if (cmd == "screenshot") {
        if (gShot && gShot->busy()) {
            gShot->cancel();
        } else if (Output* o = focusedOutput()) {
            if (!gShot || gShot->output() != o) gShot = std::make_unique<Screenshot>(o);
            gShot->start();
        }
    }
    else if (cmd.starts_with("wallpaper ")) applyWallpaper(cmd.substr(10));
    else if (cmd == "media" && !gOutputs.empty()) gOutputs.front().bar->toggleMedia();
    else if (cmd == "volume up") audio::change(2);
    else if (cmd == "volume down") audio::change(-2);
    else if (cmd == "volume mute") audio::toggleMute();
    else if (cmd == "brightness up") backlight::change(5);
    else if (cmd == "brightness down") backlight::change(-5);
    else if (cmd == "reload") {
        Config::get().load();
        Theme::get().load(Config::get().wallpaper);
        for (auto& po : gOutputs) po.wallpaper->reload();
        applyHyprColors();
        shell::redrawAll();
    }
}

void startIpc() {
    const std::string path = socketPath();
    unlink(path.c_str());
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof addr.sun_path - 1);
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 || listen(fd, 8) < 0) {
        perror("myshell: ipc socket");
        return;
    }
    Loop::get().addFd(fd, POLLIN, [fd](short) {
        const int c = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) return;
        char buf[256];
        pollfd pfd{c, POLLIN, 0};
        poll(&pfd, 1, 200);
        const ssize_t n = read(c, buf, sizeof buf - 1);
        close(c);
        if (n <= 0) return;
        std::string cmd(buf, size_t(n));
        while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == ' ')) cmd.pop_back();
        handleCommand(cmd);
    });
}

int runShell() {
    if (int fd = connectSocket(); fd >= 0) {
        close(fd);
        fprintf(stderr, "myshell is already running\n");
        return 1;
    }
    auto& app = App::get();
    if (!app.connect()) {
        fprintf(stderr, "myshell: cannot connect to Wayland\n");
        return 1;
    }
    if (!app.layerShell()) {
        fprintf(stderr, "myshell: compositor has no wlr-layer-shell\n");
        return 1;
    }
    text::init();
    Config::get().load();
    Theme::get().load(Config::get().wallpaper);

    auto redrawBars = [] {
        for (auto& po : gOutputs) po.bar->redraw();
        if (gPanel && gPanel->visible()) gPanel->redraw();
    };
    hypr::start(redrawBars);
    sys::start(2000, [redrawBars] {
        if (dbus::media().playing) dbus::mediaPollPosition();
        redrawBars();
    });
    dbus::start(redrawBars, true);
    weather::start(redrawBars);
    toggles::start(redrawBars);
    wifi::start(redrawBars);
    audio::start([] { showOsd(true); });
    backlight::start([] { showOsd(false); });
    toggles::awakeHandler = [](bool on) {
        if (!gOutputs.empty()) gOutputs.front().bar->setInhibit(on);
    };

    // Redraw the clocks on the minute.
    auto tick = std::make_shared<std::function<void()>>();
    *tick = [tick, redrawBars] {
        redrawBars();
        const time_t t = time(nullptr);
        Loop::get().addTimer(int(60 - t % 60) * 1000 + 20, false, *tick);
    };
    (*tick)();

    for (Output* o : app.outputs()) addOutput(o);
    app.onOutputAdded = addOutput;
    app.onOutputRemoved = removeOutput;
    startIpc();
    applyHyprColors();

    Loop::get().run();
    unlink(socketPath().c_str());
    return 0;
}

} // namespace

namespace shell {
void togglePanel() {
    if (gPanel && gPanel->visible()) {
        gPanel->toggle();
        return;
    }
    Output* o = focusedOutput();
    if (!o) return;
    // Reuse the panel (it may still have queued work) unless the monitor changed.
    if (!gPanel || gPanel->output() != o) gPanel = std::make_unique<Panel>(o);
    gPanel->open();
}
void openPanelSheet(int sheet) {
    const auto k = static_cast<Panel::Sheet>(sheet);
    if (gPanel && gPanel->visible()) {
        gPanel->open(k);
        return;
    }
    Output* o = focusedOutput();
    if (!o) return;
    if (!gPanel || gPanel->output() != o) gPanel = std::make_unique<Panel>(o);
    gPanel->open(k);
}
void redrawAll() {
    for (auto& po : gOutputs) po.bar->redraw();
    if (gPanel && gPanel->visible()) gPanel->redraw();
    if (gPicker && gPicker->visible()) gPicker->redraw();
}
std::vector<std::string> wallpaperList() { return listWallpapers(); }
void setWallpaper(std::string path) { applyWallpaper(std::move(path)); }
} // namespace shell

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "msg") return sendMessage(argc, argv);
    if (cmd == "lock") return runLock(argc > 2 && std::string(argv[2]) == "--preview");
    if (cmd == "-h" || cmd == "--help") {
        printf("usage: myshell [lock [--preview] | msg panel|reload|wallpaper <path|next|prev>]\n");
        return 0;
    }
    return runShell();
}

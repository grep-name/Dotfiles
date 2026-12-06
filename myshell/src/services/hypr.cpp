#include "hypr.hpp"

#include <algorithm>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../core/loop.hpp"

namespace hypr {
namespace {

State gState;
std::function<void()> gOnChange;
std::string gBuffer;
int gRefreshTimer = 0;

int connectTo(const char* name) {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    const char* instance = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!runtime || !instance) return -1;
    const std::string path = std::string(runtime) + "/hypr/" + instance + "/" + name;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof addr.sun_path) return -1;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool parseWorkspaceLine(const std::string& line, int& id) {
    return std::sscanf(line.c_str(), "workspace ID %d", &id) == 1 || std::sscanf(line.c_str(), "workspace %d", &id) == 1;
}

std::string field(const std::string& text, const char* key) {
    const std::string k = std::string("\t") + key + ": ";
    const auto p = text.find(k);
    if (p == std::string::npos) return {};
    const auto e = text.find('\n', p);
    return text.substr(p + k.size(), e == std::string::npos ? std::string::npos : e - p - k.size());
}

void refresh() {
    State s;
    std::istringstream list(request("workspaces"));
    Workspace* cur = nullptr;
    for (std::string line; std::getline(list, line);) {
        int id = 0;
        if (!line.empty() && line[0] != '\t') {
            cur = nullptr;
            if (parseWorkspaceLine(line, id) && id > 0) s.workspaces.push_back({id, 0}), cur = &s.workspaces.back();
        } else if (cur) {
            std::sscanf(line.c_str(), "\twindows: %d", &cur->windows);
        }
    }
    std::sort(s.workspaces.begin(), s.workspaces.end(), [](auto& a, auto& b) { return a.id < b.id; });
    // The biggest window on each workspace gives it its icon (like end4).
    {
        std::istringstream clients(request("clients"));
        int ws = 0, area = 0, w = 0, h = 0;
        std::string cls;
        std::map<int, int> best;
        auto commit = [&] {
            if (ws <= 0 || cls.empty()) return;
            for (auto& x : s.workspaces)
                if (x.id == ws && area > best[ws]) best[ws] = area, x.mainClass = cls;
        };
        for (std::string line; std::getline(clients, line);) {
            if (line.starts_with("Window ")) { commit(); ws = 0, area = 0, cls.clear(); }
            else if (std::sscanf(line.c_str(), "\tworkspace: %d", &ws) == 1) {}
            else if (std::sscanf(line.c_str(), "\tsize: %d,%d", &w, &h) == 2) area = w * h;
            else if (line.starts_with("\tclass: ")) cls = line.substr(8);
        }
        commit();
    }
    parseWorkspaceLine(request("activeworkspace"), s.active);
    const std::string win = request("activewindow");
    s.windowClass = field(win, "class");
    s.windowTitle = field(win, "title");
    const bool changed = s.active != gState.active || s.windowClass != gState.windowClass ||
                         s.windowTitle != gState.windowTitle || s.workspaces.size() != gState.workspaces.size() ||
                         !std::equal(s.workspaces.begin(), s.workspaces.end(), gState.workspaces.begin(),
                                     [](auto& a, auto& b) { return a.id == b.id && a.windows == b.windows && a.mainClass == b.mainClass; });
    gState = std::move(s);
    if (changed && gOnChange) gOnChange();
}

} // namespace

bool State::occupied(int id) const {
    for (auto& w : workspaces)
        if (w.id == id) return w.windows > 0;
    return false;
}

const State& state() { return gState; }

std::string request(const std::string& cmd) {
    const int fd = connectTo(".socket.sock");
    if (fd < 0) return {};
    std::string reply;
    if (send(fd, cmd.data(), cmd.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(cmd.size())) {
        char chunk[4096];
        for (ssize_t n; (n = read(fd, chunk, sizeof chunk)) > 0;) reply.append(chunk, static_cast<size_t>(n));
    }
    close(fd);
    return reply;
}

void dispatchLua(const std::string& lua) { request("dispatch " + lua); }

void focusWorkspace(int id) {
    const std::string n = std::to_string(id);
    if (request("dispatch hl.dsp.focus({ workspace = " + n + " })") == "ok") return;
    request("dispatch workspace " + n);
}

void start(std::function<void()> onChange) {
    gOnChange = std::move(onChange);
    refresh();
    const int fd = connectTo(".socket2.sock");
    if (fd < 0) return;
    Loop::get().addFd(fd, POLLIN, [fd](short rev) {
        char chunk[4096];
        const ssize_t n = read(fd, chunk, sizeof chunk);
        if (n <= 0 || (rev & POLLHUP)) return;
        gBuffer.append(chunk, static_cast<size_t>(n));
        bool relevant = false;
        for (size_t end; (end = gBuffer.find('\n')) != std::string::npos;) {
            const std::string ev = gBuffer.substr(0, gBuffer.find(">>"));
            if (ev.find("workspace") != std::string::npos || ev.starts_with("focusedmon") ||
                ev.starts_with("activewindow") || ev.ends_with("window") || ev.starts_with("movewindow") ||
                ev.starts_with("windowtitle"))
                relevant = true;
            gBuffer.erase(0, end + 1);
        }
        // Events come in bursts; refresh once per burst.
        if (relevant && !gRefreshTimer)
            gRefreshTimer = Loop::get().addTimer(16, false, [] { gRefreshTimer = 0; refresh(); });
    });
}

} // namespace hypr

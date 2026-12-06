#pragma once
#include <functional>
#include <string>
#include <vector>

// Hyprland state from its IPC sockets, updated from the event socket.
namespace hypr {

struct Workspace { int id; int windows; std::string mainClass; }; // mainClass: biggest window

struct State {
    std::vector<Workspace> workspaces; // sorted, special workspaces excluded
    int active = 0;
    std::string windowClass, windowTitle;
    bool occupied(int id) const;
};

const State& state();
void start(std::function<void()> onChange);
std::string request(const std::string& cmd);
void focusWorkspace(int id);
void dispatchLua(const std::string& lua); // e.g. hl.dsp.focus({ workspace = 3 })

} // namespace hypr

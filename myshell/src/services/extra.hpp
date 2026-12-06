#pragma once
#include <functional>
#include <string>
#include <vector>

// Weather, installed apps and the quick-settings toggles that are driven
// by small command-line tools rather than D-Bus.
namespace weather {
struct Now { bool valid = false; std::string temp, icon; };
const Now& now();
void start(std::function<void()> onChange); // refreshes every 30 minutes
}

namespace apps {
struct App { std::string name, exec, icon, keywords, wmClass, id; bool terminal = false; };
// Icon name for a window class (StartupWMClass, desktop id or name), or the class itself.
std::string iconForClass(const std::string& cls);
const std::vector<App>& all(); // loaded on first use
void reload();
std::vector<const App*> search(const std::string& query, size_t max);
void launch(const App& a);
}

namespace toggles {
struct State {
    bool awake = false, nightLight = false, airplane = false, micMuted = false, darkMode = false;
};
const State& state();
void start(std::function<void()> onChange); // reads current values once
void refreshMic();
void setAwake(bool on);  // implemented by the shell (idle inhibitor)
void setNightLight(bool on);
void setAirplane(bool on);
void setMicMuted(bool on);
void setDarkMode(bool on);
extern std::function<void(bool)> awakeHandler;
}

// Volume (PipeWire via wpctl/pactl) and screen brightness (sysfs backlight).
// onChange fires whenever the value changes, from any source.
namespace audio {
struct Sink { float volume = 0; bool muted = false; bool valid = false; };
const Sink& sink();
void start(std::function<void()> onChange);
void change(int percent); // +/- percent
void toggleMute();
}
namespace backlight {
float value(); // 0..1, -1 if no backlight
void start(std::function<void()> onChange);
void change(int percent);
}

// Wi-Fi networks through NetworkManager's nmcli.
namespace wifi {
struct Net { std::string ssid; int signal = 0; bool secure = false, active = false, known = false; };
const std::vector<Net>& networks();
bool scanning();
std::string status(const std::string& ssid); // "Connecting…", "Wrong password?" …
void start(std::function<void()> onChange);
void scan();   // list what NetworkManager has seen
void rescan(); // list now, ask the radio to scan, list again
// Known or open networks need no password.
void connect(const std::string& ssid, const std::string& password = "");
void disconnect(const std::string& ssid);
}

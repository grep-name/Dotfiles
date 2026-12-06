#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

// D-Bus backed services. All updates arrive as signals; nothing polls
// except the media position while something is playing.
namespace dbus {

bool start(std::function<void()> onChange, bool notificationServer);

struct Media {
    bool present = false, playing = false, stopped = false;
    std::string title, artist, album, artUrl, trackId, player;
    int64_t lengthUs = 0, positionUs = 0, positionAt = 0;
    double positionMs = 0; // steady clock time positionUs was read
};
const Media& media();
void mediaPlayPause();
void mediaNext();
void mediaPrevious();
void mediaPollPosition(); // refreshes positionUs
int64_t mediaPositionNow(); // extrapolated while playing
void mediaSeekTo(int64_t us);

struct Network {
    bool wifiEnabled = false, connected = false, wireless = false;
    std::string name; // connection name (usually the SSID)
};
const Network& network();
void setWifi(bool on);

struct Bluetooth {
    bool available = false, powered = false, discovering = false;
    std::string device; // first connected device, if any
};
const Bluetooth& bluetooth();
void setBluetooth(bool on);
struct BtDevice {
    std::string path, name, address, icon, status; // status: "Pairing…", "Couldn't connect"…
    bool paired = false, connected = false;
    int rssi = -1000;
};
std::vector<BtDevice> bluetoothDevices(); // connected, then paired, then by signal
void setDiscovery(bool on);
void btConnect(const std::string& path);
void btDisconnect(const std::string& path);
void btPair(const std::string& path); // pair, trust, connect

std::string powerProfile(); // "power-saver", "balanced", "performance"
void setPowerProfile(const std::string& p);

struct Notification { uint32_t id; std::string app, summary, body; int64_t time; };
const std::deque<Notification>& notifications();
void dismissNotification(uint32_t id);
void clearNotifications();
extern bool doNotDisturb;

} // namespace dbus

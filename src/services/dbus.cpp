#include "dbus.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <map>
#include <poll.h>
#include <systemd/sd-bus.h>
#include <variant>
#include <vector>

#include "../core/loop.hpp"

namespace dbus {
namespace {

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

sd_bus* gUser = nullptr;
sd_bus* gSystem = nullptr;
std::function<void()> gChanged;
void changed() {
    static bool queued = false;
    if (queued || !gChanged) return;
    queued = true;
    Loop::get().defer([] { queued = false; gChanged(); });
}

void attach(sd_bus* bus) {
    auto& loop = Loop::get();
    const int id = loop.addFd(sd_bus_get_fd(bus), POLLIN, [bus](short) {
        while (sd_bus_process(bus, nullptr) > 0) {}
    });
    loop.beforePoll.push_back([bus, id] {
        while (sd_bus_process(bus, nullptr) > 0) {}
        sd_bus_flush(bus);
        Loop::get().setFdEvents(id, static_cast<short>(sd_bus_get_events(bus)));
    });
}

// ---- reading variants ----
using Value = std::variant<std::monostate, std::string, int64_t, double, bool, std::vector<std::string>>;

Value readVariant(sd_bus_message* m) {
    char type;
    const char* contents = nullptr;
    if (sd_bus_message_peek_type(m, &type, &contents) <= 0 || type != 'v') return {};
    sd_bus_message_enter_container(m, 'v', contents);
    Value v;
    switch (contents[0]) {
    case 's': case 'o': { const char* s; sd_bus_message_read_basic(m, contents[0], &s); v = std::string(s); break; }
    case 'b': { int b; sd_bus_message_read_basic(m, 'b', &b); v = bool(b); break; }
    case 'i': { int32_t i; sd_bus_message_read_basic(m, 'i', &i); v = int64_t(i); break; }
    case 'u': { uint32_t i; sd_bus_message_read_basic(m, 'u', &i); v = int64_t(i); break; }
    case 'x': { int64_t i; sd_bus_message_read_basic(m, 'x', &i); v = i; break; }
    case 't': { uint64_t i; sd_bus_message_read_basic(m, 't', &i); v = int64_t(i); break; }
    case 'd': { double d; sd_bus_message_read_basic(m, 'd', &d); v = d; break; }
    default:
        if (!std::strcmp(contents, "as")) {
            std::vector<std::string> out;
            sd_bus_message_enter_container(m, 'a', "s");
            const char* s;
            while (sd_bus_message_read_basic(m, 's', &s) > 0) out.push_back(s);
            sd_bus_message_exit_container(m);
            v = out;
        } else {
            sd_bus_message_skip(m, contents);
        }
    }
    sd_bus_message_exit_container(m);
    return v;
}

std::string str(const Value& v) {
    if (auto* s = std::get_if<std::string>(&v)) return *s;
    if (auto* l = std::get_if<std::vector<std::string>>(&v)) return l->empty() ? "" : l->front();
    return {};
}
int64_t num(const Value& v) {
    if (auto* i = std::get_if<int64_t>(&v)) return *i;
    if (auto* d = std::get_if<double>(&v)) return int64_t(*d);
    return 0;
}
bool flag(const Value& v) { auto* b = std::get_if<bool>(&v); return b && *b; }

// Iterates an a{sv} at the read position.
template <typename F>
void eachProp(sd_bus_message* m, F f) {
    if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char* key;
        sd_bus_message_read_basic(m, 's', &key);
        f(std::string(key), m);
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
}

template <typename F>
void getAll(sd_bus* bus, const char* dest, const char* path, const char* iface, F f) {
    auto* cb = new F(std::move(f));
    sd_bus_call_method_async(bus, nullptr, dest, path, "org.freedesktop.DBus.Properties", "GetAll",
        [](sd_bus_message* m, void* ud, sd_bus_error*) -> int {
            auto* fn = static_cast<F*>(ud);
            if (!sd_bus_message_is_method_error(m, nullptr)) (*fn)(m);
            delete fn;
            return 0;
        }, cb, "s", iface);
}

void setProp(sd_bus* bus, const char* dest, const char* path, const char* iface, const char* name, char type, const void* value) {
    sd_bus_message* m = nullptr;
    sd_bus_message_new_method_call(bus, &m, dest, path, "org.freedesktop.DBus.Properties", "Set");
    sd_bus_message_append(m, "ss", iface, name);
    const char sig[2] = {type, 0};
    sd_bus_message_open_container(m, 'v', sig);
    sd_bus_message_append_basic(m, type, value);
    sd_bus_message_close_container(m);
    sd_bus_call_async(bus, nullptr, m, nullptr, nullptr, 0);
    sd_bus_message_unref(m);
}

// ---------------- MPRIS ----------------
struct Player { std::string name; Media m; int64_t touched = 0; };
std::map<std::string, Player> gPlayers; // keyed by unique bus name
Media gMedia;
std::string gActive; // unique name of the player shown

void pickActive() {
    const Player* best = nullptr;
    for (auto& [k, p] : gPlayers)
        // Browsers keep an idle "Stopped" player with no track around; that is not media.
        if (p.m.title.empty() || p.m.stopped) continue;
        else if (!best || (p.m.playing && !best->m.playing) || (p.m.playing == best->m.playing && p.touched > best->touched))
            best = &p;
    gActive.clear();
    gMedia = {};
    if (best) {
        for (auto& [k, p] : gPlayers)
            if (&p == best) gActive = k;
        gMedia = best->m;
        gMedia.present = true;
        std::string app = best->name.substr(std::string("org.mpris.MediaPlayer2.").size());
        app = app.substr(0, app.find('.'));
        if (!app.empty()) app[0] = char(std::toupper(static_cast<unsigned char>(app[0])));
        gMedia.player = app;
    }
    changed();
}

void readPlayerProps(Player& p, sd_bus_message* m) {
    eachProp(m, [&](const std::string& key, sd_bus_message* msg) {
        if (key == "PlaybackStatus") {
            const std::string st = str(readVariant(msg));
            p.m.playing = st == "Playing";
            p.m.stopped = st == "Stopped";
        } else if (key == "Metadata") {
            char t; const char* c;
            sd_bus_message_peek_type(msg, &t, &c);
            sd_bus_message_enter_container(msg, 'v', "a{sv}");
            p.m.title = p.m.artist = p.m.album = p.m.artUrl = "";
            p.m.lengthUs = 0;
            eachProp(msg, [&](const std::string& k, sd_bus_message* mm) {
                Value v = readVariant(mm);
                if (k == "xesam:title") p.m.title = str(v);
                else if (k == "xesam:artist") p.m.artist = str(v);
                else if (k == "xesam:album") p.m.album = str(v);
                else if (k == "mpris:artUrl") p.m.artUrl = str(v);
                else if (k == "mpris:length") p.m.lengthUs = num(v);
                else if (k == "mpris:trackid") p.m.trackId = str(v);
            });
            sd_bus_message_exit_container(msg);
        } else if (key == "Position") {
            p.m.positionUs = num(readVariant(msg));
            p.m.positionAt = time(nullptr);
            p.m.positionMs = nowMs();
        } else {
            sd_bus_message_skip(msg, "v");
        }
    });
    p.touched = time(nullptr);
}

void addPlayer(const std::string& name) {
    sd_bus_call_method_async(gUser, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "GetNameOwner", [](sd_bus_message* m, void* ud, sd_bus_error*) -> int {
            std::string name(static_cast<char*>(ud));
            free(ud);
            const char* owner;
            if (sd_bus_message_is_method_error(m, nullptr) || sd_bus_message_read(m, "s", &owner) < 0) return 0;
            std::string uniq = owner;
            gPlayers[uniq].name = name;
            getAll(gUser, uniq.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player", [uniq](sd_bus_message* r) {
                auto it = gPlayers.find(uniq);
                if (it == gPlayers.end()) return;
                readPlayerProps(it->second, r);
                pickActive();
            });
            return 0;
        }, strdup(name.c_str()), "s", name.c_str());
}

void callPlayer(const char* method) {
    if (gActive.empty()) return;
    sd_bus_call_method_async(gUser, nullptr, gActive.c_str(), "/org/mpris/MediaPlayer2",
                             "org.mpris.MediaPlayer2.Player", method, nullptr, nullptr, "");
}

void startMpris() {
    sd_bus_match_signal_async(gUser, nullptr, nullptr, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
        "PropertiesChanged", [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            const char* iface;
            sd_bus_message_read(m, "s", &iface);
            auto it = gPlayers.find(sd_bus_message_get_sender(m));
            if (it == gPlayers.end() || std::strcmp(iface, "org.mpris.MediaPlayer2.Player")) return 0;
            readPlayerProps(it->second, m);
            pickActive();
            mediaPollPosition(); // status or track changed: re-read where we are
            return 0;
        }, nullptr, nullptr);
    sd_bus_match_signal_async(gUser, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "NameOwnerChanged", [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            const char *name, *oldOwner, *newOwner;
            if (sd_bus_message_read(m, "sss", &name, &oldOwner, &newOwner) < 0) return 0;
            if (!std::string_view(name).starts_with("org.mpris.MediaPlayer2.") ||
                std::string_view(name).ends_with("playerctld")) return 0;
            if (*oldOwner) gPlayers.erase(oldOwner);
            if (*newOwner) addPlayer(name);
            pickActive();
            return 0;
        }, nullptr, nullptr);
    sd_bus_call_method_async(gUser, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "ListNames", [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            if (sd_bus_message_enter_container(m, 'a', "s") <= 0) return 0;
            const char* n;
            while (sd_bus_message_read_basic(m, 's', &n) > 0)
                if (std::string_view(n).starts_with("org.mpris.MediaPlayer2.") &&
                    !std::string_view(n).ends_with("playerctld")) addPlayer(n);
            return 0;
        }, nullptr, "");
}

// ---------------- NetworkManager ----------------
Network gNet;
std::string gPrimary;

void readActiveConnection() {
    if (gPrimary.empty() || gPrimary == "/") {
        gNet.connected = false, gNet.name.clear();
        changed();
        return;
    }
    getAll(gSystem, "org.freedesktop.NetworkManager", gPrimary.c_str(), "org.freedesktop.NetworkManager.Connection.Active",
           [](sd_bus_message* m) {
               eachProp(m, [](const std::string& k, sd_bus_message* msg) {
                   Value v = readVariant(msg);
                   if (k == "Id") gNet.name = str(v);
                   else if (k == "Type") gNet.wireless = str(v) == "802-11-wireless";
               });
               gNet.connected = true;
               changed();
           });
}

void readNM(sd_bus_message* m) {
    eachProp(m, [](const std::string& k, sd_bus_message* msg) {
        Value v = readVariant(msg);
        if (k == "WirelessEnabled") gNet.wifiEnabled = flag(v);
        else if (k == "PrimaryConnection") { gPrimary = str(v); readActiveConnection(); }
    });
    changed();
}

void startNM() {
    getAll(gSystem, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager", "org.freedesktop.NetworkManager", readNM);
    sd_bus_match_signal_async(gSystem, nullptr, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.DBus.Properties", "PropertiesChanged", [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            const char* iface;
            sd_bus_message_read(m, "s", &iface);
            readNM(m);
            return 0;
        }, nullptr, nullptr);
}

// ---------------- BlueZ ----------------
Bluetooth gBt;
std::string gAdapter;
std::map<std::string, BtDevice> gDevices; // by object path
std::map<std::string, std::string> gBtStatus; // path -> "Pairing…", "Failed" etc.
int gBtTimer = 0;

void updateBtDevice() {
    gBt.device.clear();
    for (auto& [p, d] : gDevices)
        if (d.connected) { gBt.device = d.name; break; }
    changed();
}

void checkRepairs();

void readBluez() {
    sd_bus_call_method_async(gSystem, nullptr, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
        [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            if (sd_bus_message_is_method_error(m, nullptr)) return 0;
            gDevices.clear();
            sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}");
            while (sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}") > 0) {
                const char* path;
                sd_bus_message_read_basic(m, 'o', &path);
                sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
                while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0) {
                    const char* iface;
                    sd_bus_message_read_basic(m, 's', &iface);
                    const bool adapter = !std::strcmp(iface, "org.bluez.Adapter1");
                    const bool device = !std::strcmp(iface, "org.bluez.Device1");
                    eachProp(m, [&](const std::string& k, sd_bus_message* msg) {
                        Value v = readVariant(msg);
                        if (adapter && k == "Powered") gBt.powered = flag(v), gAdapter = path, gBt.available = true;
                        if (adapter && k == "Discovering") gBt.discovering = flag(v);
                        if (!device) return;
                        auto& d = gDevices[path];
                        d.path = path;
                        if (k == "Alias") d.name = str(v);
                        else if (k == "Address") d.address = str(v);
                        else if (k == "Icon") d.icon = str(v);
                        else if (k == "Connected") d.connected = flag(v);
                        else if (k == "Paired") d.paired = flag(v);
                        else if (k == "RSSI") d.rssi = int(num(v));
                    });
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
                sd_bus_message_exit_container(m);
            }
            updateBtDevice();
            checkRepairs();
            return 0;
        }, nullptr, "");
}

// Signals come in floods while scanning; re-read at most every 200 ms.
int refreshBluez(sd_bus_message*, void*, sd_bus_error*) {
    if (!gBtTimer) gBtTimer = Loop::get().addTimer(200, false, [] { gBtTimer = 0; readBluez(); });
    return 0;
}

// Pairing agent: "NoInputNoOutput" so devices pair with "just works";
// any confirmation request is for a pairing the user started here.
int agentOk(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, ""); }
int agentPin(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "s", "0000"); }
int agentPasskey(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "u", 0u); }
const sd_bus_vtable kAgentVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release", "", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPinCode", "o", "s", agentPin, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPinCode", "os", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPasskey", "o", "u", agentPasskey, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPasskey", "ouq", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestConfirmation", "ou", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestAuthorization", "o", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AuthorizeService", "os", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Cancel", "", "", agentOk, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};

void startBluez() {
    readBluez();
    sd_bus_add_match_async(gSystem, nullptr,
        "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
        refreshBluez, nullptr, nullptr);
    sd_bus_add_match_async(gSystem, nullptr, "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.ObjectManager'",
                           refreshBluez, nullptr, nullptr);
    sd_bus_add_object_vtable(gSystem, nullptr, "/myshell/agent", "org.bluez.Agent1", kAgentVtable, nullptr);
    sd_bus_call_method_async(gSystem, nullptr, "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                             nullptr, nullptr, "os", "/myshell/agent", "NoInputNoOutput");
}

// Devices whose stored pairing the other side has forgotten (earbuds reset or
// paired elsewhere): myshell forgets them too, scans, and pairs again as soon as
// they show up in pairing mode. path -> when the re-pair started (ms).
struct Repair { double since; BtDevice dev; };
std::map<std::string, Repair> gRepair;

double monoMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

void startRepair(const std::string& path) {
    if (gAdapter.empty()) return;
    BtDevice dev;
    if (auto d = gDevices.find(path); d != gDevices.end()) dev = d->second;
    dev.paired = dev.connected = false;
    gRepair[path] = {monoMs(), dev};
    gBtStatus[path] = "Put it in pairing mode";
    sd_bus_call_method_async(gSystem, nullptr, "org.bluez", gAdapter.c_str(), "org.bluez.Adapter1", "RemoveDevice",
        [](sd_bus_message*, void*, sd_bus_error*) -> int {
            sd_bus_call_method_async(gSystem, nullptr, "org.bluez", gAdapter.c_str(), "org.bluez.Adapter1",
                                     "StartDiscovery", nullptr, nullptr, "");
            return 0;
        }, nullptr, "o", path.c_str());
    changed();
}

// Called after every device re-read: pair a forgotten device once it reappears.
void checkRepairs() {
    const double now = monoMs();
    for (auto it = gRepair.begin(); it != gRepair.end();) {
        auto d = gDevices.find(it->first);
        if (d != gDevices.end() && !d->second.paired) {
            const std::string path = it->first;
            it = gRepair.erase(it);
            btPair(path);
        } else if (now - it->second.since > 90000) { // gave up: not put in pairing mode
            gBtStatus[it->first] = "Couldn't connect";
            it = gRepair.erase(it);
        } else {
            ++it;
        }
    }
}

void btCall(const std::string& path, const char* method, const char* status, std::function<void(bool)> then = nullptr) {
    gBtStatus[path] = status;
    changed();
    struct Ctx { std::string path; std::function<void(bool)> then; bool connect; };
    auto* cb = new Ctx{path, std::move(then), !std::strcmp(method, "Connect")};
    sd_bus_call_method_async(gSystem, nullptr, "org.bluez", path.c_str(), "org.bluez.Device1", method,
        [](sd_bus_message* m, void* ud, sd_bus_error*) -> int {
            auto* c = static_cast<Ctx*>(ud);
            const bool ok = !sd_bus_message_is_method_error(m, nullptr);
            const sd_bus_error* e = ok ? nullptr : sd_bus_message_get_error(m);
            const std::string msg = e && e->message ? e->message : "";
            const std::string name = e && e->name ? e->name : "";
            if (ok) gBtStatus.erase(c->path);
            else gBtStatus[c->path] = "Couldn't connect";
            // The device no longer knows our link key: pair from scratch.
            if (!ok && c->connect &&
                (msg.find("key-missing") != std::string::npos || name == "org.bluez.Error.AuthenticationFailed" ||
                 name == "org.bluez.Error.AuthenticationRejected"))
                startRepair(c->path);
            if (c->then) c->then(ok);
            changed();
            delete c;
            return 0;
        }, cb, "");
}

// ---------------- power profiles ----------------
std::string gProfile;
void startPower() {
    auto read = [](sd_bus_message* m) {
        eachProp(m, [](const std::string& k, sd_bus_message* msg) {
            Value v = readVariant(msg);
            if (k == "ActiveProfile") gProfile = str(v);
        });
        changed();
    };
    getAll(gSystem, "net.hadess.PowerProfiles", "/net/hadess/PowerProfiles", "net.hadess.PowerProfiles", read);
    sd_bus_match_signal_async(gSystem, nullptr, "net.hadess.PowerProfiles", "/net/hadess/PowerProfiles",
        "org.freedesktop.DBus.Properties", "PropertiesChanged", [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            const char* iface;
            sd_bus_message_read(m, "s", &iface);
            eachProp(m, [](const std::string& k, sd_bus_message* msg) {
                Value v = readVariant(msg);
                if (k == "ActiveProfile") gProfile = str(v);
            });
            changed();
            return 0;
        }, nullptr, nullptr);
}

// ---------------- notification server ----------------
std::deque<Notification> gNotes;
uint32_t gNextId = 1;

int onNotify(sd_bus_message* m, void*, sd_bus_error*) {
    const char *app, *icon, *summary, *body;
    uint32_t replaces;
    sd_bus_message_read(m, "susss", &app, &replaces, &icon, &summary, &body);
    sd_bus_message_skip(m, "asa{sv}i");
    const uint32_t id = replaces ? replaces : gNextId++;
    std::erase_if(gNotes, [id](auto& n) { return n.id == id; });
    gNotes.push_front({id, app, summary, body, time(nullptr)});
    if (gNotes.size() > 50) gNotes.pop_back();
    changed();
    return sd_bus_reply_method_return(m, "u", id);
}
int onClose(sd_bus_message* m, void*, sd_bus_error*) {
    uint32_t id;
    sd_bus_message_read(m, "u", &id);
    dismissNotification(id);
    return sd_bus_reply_method_return(m, "");
}
int onCaps(sd_bus_message* m, void*, sd_bus_error*) {
    sd_bus_message* r;
    sd_bus_message_new_method_return(m, &r);
    sd_bus_message_append_strv(r, const_cast<char**>((const char*[]){"body", "persistence", nullptr}));
    const int ret = sd_bus_send(nullptr, r, nullptr);
    sd_bus_message_unref(r);
    return ret;
}
int onInfo(sd_bus_message* m, void*, sd_bus_error*) {
    return sd_bus_reply_method_return(m, "ssss", "myshell", "myshell", "0.1", "1.2");
}

const sd_bus_vtable kNotifyVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", onNotify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification", "u", "", onClose, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetCapabilities", "", "as", onCaps, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "", "ssss", onInfo, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
    SD_BUS_SIGNAL("ActionInvoked", "us", 0),
    SD_BUS_VTABLE_END};

} // namespace

bool doNotDisturb = false;

bool start(std::function<void()> onChange, bool notificationServer) {
    gChanged = std::move(onChange);
    if (sd_bus_open_user(&gUser) >= 0) {
        attach(gUser);
        startMpris();
        if (notificationServer) {
            sd_bus_add_object_vtable(gUser, nullptr, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                                     kNotifyVtable, nullptr);
            sd_bus_request_name_async(gUser, nullptr, "org.freedesktop.Notifications", 0, nullptr, nullptr);
        }
    }
    if (sd_bus_open_system(&gSystem) >= 0) {
        attach(gSystem);
        startNM();
        startBluez();
        startPower();
    }
    return gUser || gSystem;
}

const Media& media() { return gMedia; }
void mediaPlayPause() { callPlayer("PlayPause"); }
void mediaNext() { callPlayer("Next"); }
void mediaPrevious() { callPlayer("Previous"); }
void mediaSeekTo(int64_t us) {
    if (gActive.empty() || gMedia.trackId.empty()) return;
    sd_bus_call_method_async(gUser, nullptr, gActive.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
                             "SetPosition", nullptr, nullptr, "ox", gMedia.trackId.c_str(), us);
    gMedia.positionUs = us;
    gMedia.positionMs = nowMs();
    changed();
}
int64_t mediaPositionNow() {
    if (!gMedia.playing || gMedia.positionMs == 0) return gMedia.positionUs;
    const int64_t p = gMedia.positionUs + int64_t((nowMs() - gMedia.positionMs) * 1000);
    return gMedia.lengthUs > 0 ? std::min(p, gMedia.lengthUs) : p;
}
void mediaPollPosition() {
    if (gActive.empty()) return;
    sd_bus_call_method_async(gUser, nullptr, gActive.c_str(), "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
        "Get", [](sd_bus_message* m, void*, sd_bus_error*) -> int {
            if (sd_bus_message_is_method_error(m, nullptr)) return 0;
            gMedia.positionUs = num(readVariant(m));
            gMedia.positionMs = nowMs();
            if (auto it = gPlayers.find(gActive); it != gPlayers.end())
                it->second.m.positionUs = gMedia.positionUs, it->second.m.positionMs = gMedia.positionMs;
            changed();
            return 0;
        }, nullptr, "ss", "org.mpris.MediaPlayer2.Player", "Position");
}

const Network& network() { return gNet; }
void setWifi(bool on) {
    const int v = on;
    setProp(gSystem, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager", "org.freedesktop.NetworkManager",
            "WirelessEnabled", 'b', &v);
}

const Bluetooth& bluetooth() { return gBt; }

std::vector<BtDevice> bluetoothDevices() {
    std::vector<BtDevice> out;
    for (auto& [p, d] : gDevices) {
        BtDevice x = d;
        if (auto it = gBtStatus.find(p); it != gBtStatus.end()) x.status = it->second;
        // Unnamed devices show their address as the alias; skip them unless known.
        std::string flat = x.name;
        std::replace(flat.begin(), flat.end(), '-', ':');
        if (!x.paired && !x.connected && (x.name.empty() || flat == x.address)) continue;
        out.push_back(x);
    }
    // forgotten while re-pairing: keep the row (and its hint) until it reappears
    for (auto& [p, r] : gRepair) {
        if (gDevices.count(p)) continue;
        BtDevice x = r.dev;
        x.path = p;
        if (auto it = gBtStatus.find(p); it != gBtStatus.end()) x.status = it->second;
        out.push_back(x);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) {
        if (a.connected != b.connected) return a.connected;
        if (a.paired != b.paired) return a.paired;
        return a.rssi > b.rssi;
    });
    return out;
}

void setDiscovery(bool on) {
    if (gAdapter.empty() || on == gBt.discovering) return;
    sd_bus_call_method_async(gSystem, nullptr, "org.bluez", gAdapter.c_str(), "org.bluez.Adapter1",
                             on ? "StartDiscovery" : "StopDiscovery", nullptr, nullptr, "");
}

void btConnect(const std::string& path) { btCall(path, "Connect", "Connecting…"); }
void btDisconnect(const std::string& path) { btCall(path, "Disconnect", "Disconnecting…"); }
void btPair(const std::string& path) {
    btCall(path, "Pair", "Pairing…", [path](bool ok) {
        if (!ok) return;
        const int yes = 1;
        setProp(gSystem, "org.bluez", path.c_str(), "org.bluez.Device1", "Trusted", 'b', &yes);
        btConnect(path);
    });
}
void setBluetooth(bool on) {
    if (gAdapter.empty()) return;
    const int v = on;
    setProp(gSystem, "org.bluez", gAdapter.c_str(), "org.bluez.Adapter1", "Powered", 'b', &v);
}

std::string powerProfile() { return gProfile; }
void setPowerProfile(const std::string& p) {
    const char* s = p.c_str();
    setProp(gSystem, "net.hadess.PowerProfiles", "/net/hadess/PowerProfiles", "net.hadess.PowerProfiles", "ActiveProfile", 's', s);
}

const std::deque<Notification>& notifications() { return gNotes; }
void dismissNotification(uint32_t id) {
    const auto before = gNotes.size();
    std::erase_if(gNotes, [id](auto& n) { return n.id == id; });
    if (gNotes.size() != before && gUser)
        sd_bus_emit_signal(gUser, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                           "NotificationClosed", "uu", id, 2u);
    changed();
}
void clearNotifications() {
    while (!gNotes.empty()) dismissNotification(gNotes.front().id);
}

} // namespace dbus

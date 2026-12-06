#include "sys.hpp"

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../core/loop.hpp"

namespace fs = std::filesystem;

namespace sys {
namespace {

Stats gStats;
unsigned long long gIdle = 0, gTotal = 0;
std::string gTempPath, gBatPath;

long readLong(const std::string& path) {
    std::ifstream in(path);
    long v = -1;
    in >> v;
    return v;
}

void findSensors() {
    // Prefer the CPU package sensor (k10temp on AMD, coretemp on Intel).
    for (auto& e : fs::directory_iterator("/sys/class/hwmon")) {
        std::ifstream in(e.path() / "name");
        std::string name;
        in >> name;
        if (name == "k10temp" || name == "coretemp" || name == "zenpower") {
            gTempPath = (e.path() / "temp1_input").string();
            break;
        }
    }
    if (gTempPath.empty() && fs::exists("/sys/class/thermal/thermal_zone0/temp"))
        gTempPath = "/sys/class/thermal/thermal_zone0/temp";
    for (auto& e : fs::directory_iterator("/sys/class/power_supply")) {
        std::ifstream in(e.path() / "type");
        std::string type;
        in >> type;
        if (type == "Battery") { gBatPath = e.path().string(); break; }
    }
}

bool sample() {
    Stats s = gStats;
    if (std::ifstream in("/proc/stat"); in) {
        std::string cpu;
        unsigned long long v[10] = {};
        in >> cpu;
        for (auto& x : v) in >> x;
        const unsigned long long idle = v[3] + v[4], total = v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
        if (gTotal && total > gTotal) s.cpu = 1.0f - float(idle - gIdle) / float(total - gTotal);
        gIdle = idle, gTotal = total;
    }
    if (std::ifstream in("/proc/meminfo"); in) {
        std::string key;
        long total = 0, avail = 0, val;
        std::string unit;
        while (in >> key >> val >> unit) {
            if (key == "MemTotal:") total = val;
            else if (key == "MemAvailable:") { avail = val; break; }
        }
        if (total) s.ram = 1.0f - float(avail) / float(total);
    }
    if (!gTempPath.empty()) s.tempC = readLong(gTempPath) / 1000.0f;
    if (!gBatPath.empty()) {
        s.battery = int(readLong(gBatPath + "/capacity"));
        std::ifstream in(gBatPath + "/status");
        std::string st;
        in >> st;
        s.charging = st == "Charging" || st == "Full";
    }
    const bool changed = int(s.cpu * 100) != int(gStats.cpu * 100) || int(s.ram * 100) != int(gStats.ram * 100) ||
                         int(s.tempC) != int(gStats.tempC) || s.battery != gStats.battery || s.charging != gStats.charging;
    gStats = s;
    return changed;
}

} // namespace

const Stats& stats() { return gStats; }

void start(int intervalMs, std::function<void()> onChange) {
    findSensors();
    sample();
    Loop::get().addTimer(intervalMs, true, [onChange] {
        if (sample() && onChange) onChange();
    });
}

void run(std::vector<std::string> argv, std::function<void(std::string)> onDone) {
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC)) return;
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], 1);
        const int devnull = open("/dev/null", O_RDWR);
        dup2(devnull, 0);
        dup2(devnull, 2);
        std::vector<char*> args;
        for (auto& a : argv) args.push_back(a.data());
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) { close(pipefd[0]); return; }
    auto out = std::make_shared<std::string>();
    auto id = std::make_shared<int>(0);
    *id = Loop::get().addFd(pipefd[0], POLLIN, [fd = pipefd[0], pid, out, id, onDone](short) {
        char buf[4096];
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) { out->append(buf, static_cast<size_t>(n)); return; }
        Loop::get().removeFd(*id);
        close(fd);
        waitpid(pid, nullptr, 0);
        if (onDone) onDone(*out);
    });
}

void spawn(const std::string& shellCommand) {
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) {
            const int devnull = open("/dev/null", O_RDWR);
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            execl("/bin/sh", "sh", "-c", shellCommand.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, nullptr, 0);
}

} // namespace sys

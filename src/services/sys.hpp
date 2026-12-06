#pragma once
#include <functional>
#include <string>
#include <vector>

namespace sys {

struct Stats {
    float cpu = 0;        // 0..1
    float ram = 0;        // 0..1
    float tempC = 0;
    int battery = -1;     // percent, -1 if none
    bool charging = false;
};
const Stats& stats();
void start(int intervalMs, std::function<void()> onChange);

// Runs a command without blocking; onDone gets its stdout.
void run(std::vector<std::string> argv, std::function<void(std::string)> onDone = nullptr);
// Starts a detached program (apps, settings tools).
void spawn(const std::string& shellCommand);

} // namespace sys

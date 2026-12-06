#include "loop.hpp"

#include <algorithm>
#include <cerrno>
#include <poll.h>
#include <sys/timerfd.h>
#include <unistd.h>

Loop& Loop::get() {
    static Loop loop;
    return loop;
}

int Loop::addFd(int fd, short events, FdCb cb) {
    watches_.push_back({nextId_, fd, events, std::move(cb), false});
    return nextId_++;
}

void Loop::removeFd(int id) {
    for (auto& w : watches_)
        if (w.id == id) w.fd = -1, w.cb = nullptr; // swept after dispatch
}

void Loop::setFdEvents(int id, short events) {
    for (auto& w : watches_)
        if (w.id == id) w.events = events;
}

int Loop::addTimer(int ms, bool repeat, Cb cb) {
    const int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    itimerspec spec{};
    spec.it_value.tv_sec = ms / 1000;
    spec.it_value.tv_nsec = (ms % 1000) * 1000000L;
    if (spec.it_value.tv_sec == 0 && spec.it_value.tv_nsec == 0) spec.it_value.tv_nsec = 1;
    if (repeat) spec.it_interval = spec.it_value;
    timerfd_settime(fd, 0, &spec, nullptr);
    const int id = nextId_;
    watches_.push_back({id, fd, POLLIN, [this, fd, id, repeat, cb = std::move(cb)](short) {
        uint64_t n;
        if (read(fd, &n, sizeof n) < 0) return;
        if (!repeat) cancelTimer(id);
        cb();
    }, true});
    ++nextId_;
    return id;
}

void Loop::cancelTimer(int id) {
    for (auto& w : watches_)
        if (w.id == id && w.fd >= 0) {
            close(w.fd);
            w.fd = -1;
            w.cb = nullptr;
        }
}

void Loop::defer(Cb cb) { deferred_.push_back(std::move(cb)); }

void Loop::run() {
    std::vector<pollfd> fds;
    std::vector<int> ids;
    while (running_) {
        while (!deferred_.empty()) {
            auto batch = std::move(deferred_);
            deferred_.clear();
            for (auto& cb : batch) cb();
        }
        for (auto& cb : beforePoll) cb();

        std::erase_if(watches_, [](const Watch& w) { return w.fd < 0; });
        fds.clear();
        ids.clear();
        for (auto& w : watches_) {
            fds.push_back({w.fd, w.events, 0});
            ids.push_back(w.id);
        }
        const int timeout = deferred_.empty() ? -1 : 0;
        if (poll(fds.data(), fds.size(), timeout) < 0) {
            if (errno == EINTR) { for (auto& cb : afterPoll) cb(); continue; }
            break;
        }
        for (auto& cb : afterPoll) cb();
        for (size_t i = 0; i < fds.size(); ++i) {
            if (!fds[i].revents) continue;
            for (auto& w : watches_)
                if (w.id == ids[i] && w.cb) {
                    auto cb = w.cb; // the callback may add or remove watches
                    cb(fds[i].revents);
                    break;
                }
        }
    }
}

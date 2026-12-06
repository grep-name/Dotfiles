#pragma once
#include <cstdint>
#include <functional>
#include <vector>

// Single-threaded poll() loop. Everything in the shell runs from here, so
// nothing wakes up unless a file descriptor or a timer fires.
class Loop {
public:
    using FdCb = std::function<void(short revents)>;
    using Cb = std::function<void()>;

    static Loop& get();

    int addFd(int fd, short events, FdCb cb);   // returns a watch id
    void removeFd(int id);
    void setFdEvents(int id, short events);

    int addTimer(int ms, bool repeat, Cb cb);    // returns a timer id
    void cancelTimer(int id);

    void defer(Cb cb);                           // run once, after the current batch
    void run();
    void quit() { running_ = false; }

    // Called before every poll(); used by Wayland to flush and prepare reads.
    std::vector<Cb> beforePoll;
    // Called after every poll(), whatever woke it.
    std::vector<Cb> afterPoll;

private:
    struct Watch { int id; int fd; short events; FdCb cb; bool timer; };
    std::vector<Watch> watches_;
    std::vector<Cb> deferred_;
    int nextId_ = 1;
    bool running_ = true;
};

#pragma once

#include <condition_variable>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "mess_event.h"

// Workers never mutate the scheduler or protocol engine. Effects retain the
// original router-id / program order and are replayed by the scheduler.
struct RouterEffect {
    enum Kind { EVENT, PROTOCOL, FINISHED } kind;
    mess_event event;
    time_type time;
    flit_template flit;
    explicit RouterEffect(const mess_event &e) : kind(EVENT), event(e), time(0) {}
    RouterEffect(time_type t, const flit_template &f)
        : kind(PROTOCOL), event(0, ROUTER_), time(t), flit(f) {}
    RouterEffect() : kind(FINISHED), event(0, ROUTER_), time(0) {}
};
extern thread_local std::vector<RouterEffect> *router_effects;
bool defer_event(const mess_event &event);
bool defer_protocol(time_type time, const flit_template &flit);
bool defer_finished();

class RouterPool {
  public:
    explicit RouterPool(unsigned workers);
    ~RouterPool();
    void run(unsigned jobs, const std::function<void(unsigned)> &fn);
    unsigned size() const { return threads_.size(); }
    unsigned peakActive() const { return peak_.load(); }
  private:
    void work();
    std::mutex mutex_;
    std::condition_variable ready_, done_;
    std::vector<std::thread> threads_;
    std::function<void(unsigned)> fn_;
    unsigned epoch_ = 0, next_ = 0, jobs_ = 0, waiting_ = 0;
    bool stopping_ = false;
    std::atomic<unsigned> active_{0}, peak_{0};
};

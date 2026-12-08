#include "net_parallel.h"

thread_local std::vector<RouterEffect> *router_effects = nullptr;
bool defer_event(const mess_event &e) {
    if (!router_effects) return false;
    router_effects->emplace_back(e); return true;
}
bool defer_protocol(time_type t, const flit_template &f) {
    if (!router_effects) return false;
    router_effects->emplace_back(t, f); return true;
}
bool defer_finished() {
    if (!router_effects) return false;
    router_effects->emplace_back(); return true;
}

RouterPool::RouterPool(unsigned n) {
    for (unsigned i = 0; i < n; ++i) threads_.emplace_back(&RouterPool::work, this);
}
RouterPool::~RouterPool() {
    { std::lock_guard<std::mutex> lock(mutex_); stopping_ = true; }
    ready_.notify_all();
    for (auto &thread : threads_) thread.join();
}
void RouterPool::run(unsigned n, const std::function<void(unsigned)> &fn) {
    if (threads_.empty() || n < 2) {
        for (unsigned i = 0; i < n; ++i) fn(i);
        return;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    fn_ = fn; jobs_ = n; next_ = 0; waiting_ = threads_.size(); ++epoch_;
    ready_.notify_all();
    done_.wait(lock, [this] { return waiting_ == 0; });
    fn_ = nullptr;
}
void RouterPool::work() {
    unsigned seen = 0;
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        ready_.wait(lock, [this, seen] { return stopping_ || epoch_ != seen; });
        if (stopping_) return;
        seen = epoch_;
        while (next_ < jobs_) {
            unsigned job = next_++;
            lock.unlock();
            unsigned active = ++active_, peak = peak_.load();
            while (peak < active && !peak_.compare_exchange_weak(peak, active)) {}
            fn_(job);
            --active_;
            lock.lock();
        }
        if (--waiting_ == 0) done_.notify_one();
    }
}

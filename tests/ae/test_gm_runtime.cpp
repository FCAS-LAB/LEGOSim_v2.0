#include "gm_runtime.h"
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>

int main() {
    GmRuntime runtime;
    std::mutex mutex;
    std::condition_variable cv;
    unsigned delivered = 0;
    runtime.setCommitSink([&](std::vector<GmCommittedEvent> &events) {
        std::lock_guard<std::mutex> lock(mutex);
        delivered += events.size();
        runtime.acknowledgeDelivered(events);
        cv.notify_all();
    });
    std::vector<GmRuntime::TopoNode> nodes = {
        {0, -1, 0, {1, 2}, {}},
        {1, 0, 1, {}, {"0,0", "0,1"}},
        {2, 0, 1, {}, {"1,0", "1,1"}}
    };
    std::map<std::string, double> clocks = {{"0,0",0},{"0,1",0},{"1,0",0},{"1,1",0}};
    std::map<std::string, char> frozen;
    runtime.start(nodes, 0, clocks, frozen);
    auto event = [&](int x, double t, int dst_x) {
        GmMessage m = {}; m.type = GmMessage::MSG_EVENT; m.sender = -1;
        m.src_x=x; m.src_y=0; m.dst_x=dst_x; m.dst_y=1; m.time=t; m.pac_size=8;
        runtime.reserveEvent(t); runtime.post({m});
    };
    auto progress = [&](int x, int y, double t) {
        GmMessage m = {}; m.type = GmMessage::MSG_PROGRESS; m.src_x=x; m.src_y=y;
        m.thread=x*2+y; m.time=t; runtime.post({m});
    };
    auto wait = [&](unsigned count) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!cv.wait_for(lock, std::chrono::seconds(5), [&] { return delivered >= count; }))
            throw std::runtime_error("GM commit timeout");
    };
    event(0,50,0); event(1,50,1); event(0,50,1);
    progress(0,0,100); progress(0,1,100);
    wait(1); // The other leaf remains at zero; first domain commits locally.
    { std::lock_guard<std::mutex> lock(mutex);
      if (delivered != 1) throw std::runtime_error("Cross-domain frontier bypassed"); }
    progress(1,0,100); progress(1,1,100); wait(3);
    for (int i=0;i<200;++i) event(i%2,200+i,i%2);
    // Rebuild with pending or pipe-in-flight events; identities must not be lost.
    nodes[1].members={"0,0","1,0"}; nodes[2].members={"0,1","1,1"};
    for (auto &clock : clocks) clock.second=100;
    runtime.start(nodes,0,clocks,frozen);
    for(int x=0;x<2;++x) for(int y=0;y<2;++y) progress(x,y,1000);
    wait(203);
    runtime.stop();
    if (delivered != 203 || runtime.heldMin() >= 0)
        throw std::runtime_error("GM event accounting mismatch");
    std::cout << "PASS GM local/cross frontiers, rebuild migration, exact-once drain\n";
}

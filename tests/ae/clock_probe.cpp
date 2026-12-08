#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include "sync_protocol.h"
using Clock = std::chrono::steady_clock;
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const int x=std::atoi(argv[1]), role=std::atoi(argv[2]), delay=std::atoi(argv[3]);
    InterChiplet::TimeType t=10;
    auto transfer=[&] {
        if (role==0) {
            t=InterChiplet::writeSync(t,x,0,x,1,64,0).m_cycle_resp;
            t=InterChiplet::readSync(t,x,1,x,0,64,0).m_cycle_resp;
        } else {
            t=InterChiplet::readSync(t,x,0,x,1,64,0).m_cycle_resp;
            t=InterChiplet::writeSync(t,x,1,x,0,64,0).m_cycle_resp;
        }
    };
    for (int i=0;i<3;++i) {
        transfer(); t+=1000;
        InterChiplet::cycleSync(t);
    }
    // Disjoint routes: x=0 uses only (0,0)-(0,1), x=3 only (3,0)-(3,1).
    if (x==3) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    t+=10000;
    const auto begin=Clock::now();
    transfer();
    const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-begin).count();
    std::cout << "PROBE " << x << " " << role << " wait_ns " << ns << std::endl;
    if (x==0 && role==0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    InterChiplet::cycleSync(t+1000);
    return 0;
}

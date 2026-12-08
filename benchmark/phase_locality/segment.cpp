// A drained communication epoch. No architectural state is moved between NoIs.
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include "sync_protocol.h"
int main(int argc,char **argv) {
    if(argc!=5)return 2;
    // Protocol frames use atomic writes. Suppress buffered response echoes so
    // a split diagnostic cannot be mistaken for a new command at process exit.
    std::cout.setstate(std::ios_base::failbit);
    int rank=std::atoi(argv[1]);
    InterChiplet::TimeType now=std::atoll(argv[3]),end=std::atoll(argv[4]);
    int x=rank/4,y=rank%4;
    std::ifstream input(argv[2]);long long planned;int src,dst,bytes;
    if(!input)return 2;
    InterChiplet::cycleSync(now);
    while(input>>planned>>src>>dst>>bytes) {
        if(rank!=src && rank!=dst)continue;
        auto t=std::max(now,static_cast<InterChiplet::TimeType>(planned));
        auto response=rank==src ? InterChiplet::writeSync(t,src/4,src%4,dst/4,dst%4,bytes,0)
                               : InterChiplet::readSync(t,src/4,src%4,dst/4,dst%4,bytes,0);
        now=std::max(t,response.m_cycle_resp)+1;
        InterChiplet::cycleSync(now);
    }
    now=std::max(now,end);
    InterChiplet::cycleSync(now);
    std::string marker="\nSEGMENT_END "+std::to_string(rank)+" "+std::to_string(now)+"\n";
    if(::write(STDOUT_FILENO,marker.data(),marker.size())!=static_cast<ssize_t>(marker.size()))return 2;
    return 0;
}

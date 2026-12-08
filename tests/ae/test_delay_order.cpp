#include "net_delay.h"
#include <fstream>
#include <stdexcept>
#include <cstdio>
#include <iostream>
static void require(bool condition){if(!condition)throw std::runtime_error("FIFO delay ordering failed");}
int main(){
    NetworkDelayStruct delay;
    InterChiplet::SyncCommand cmd{};cmd.m_src={0,0};cmd.m_dst={1,0};cmd.m_desc=0;
    cmd.m_type=InterChiplet::SC_WRITE;
    for (int i=0;i<3;++i){cmd.m_cycle1=100+10*i;cmd.m_pac_size=i==0?3:i==1?2:5;delay.registerNormalWrite(cmd);}
    const char *file="delay-order.txt";
    {std::ofstream out(file);out<<"110 0 0 1 0 0 2 2 0 10\n120 0 0 1 0 0 5 2 0 20\n";}
    delay.loadDelayInfo(file,1);
    cmd.m_type=InterChiplet::SC_READ;cmd.m_cycle1=0;cmd.m_pac_size=3;
    require(!delay.hasDelayInfo(cmd)); // Later packets cannot satisfy the head read.
    {std::ofstream out(file,std::ios::app);out<<"100 0 0 1 0 0 3 2 0 60\n";}
    delay.loadDelayInfo(file,1);require(delay.hasDelayInfo(cmd));require(delay.getEndCycle(cmd)==160);
    cmd.m_pac_size=2;require(delay.hasDelayInfo(cmd));require(delay.getEndCycle(cmd)==160);
    cmd.m_pac_size=5;require(delay.hasDelayInfo(cmd));require(delay.getEndCycle(cmd)==160);
    require(!delay.hasDelayInfo(cmd));std::remove(file);
    std::cout<<"PASS exact send/size matching, reordered VC arrivals, FIFO read completion\n";
}

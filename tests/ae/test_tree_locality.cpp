#include "hier_sync_tree.h"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sstream>
#include <cstdio>

static void check(bool star) {
    const std::string output = star ? "star-profile.txt" : "communities-profile.txt";
    HierSyncTree tree;
    tree.configure(true,1000,10000,4,0,0,output,0.5);
    tree.setThreadCount(16);
    auto write = [&](int a,int b) {
        InterChiplet::SyncCommand cmd{};
        cmd.m_type=InterChiplet::SC_WRITE; cmd.m_src_thread_id=a;
        cmd.m_src={a/4,a%4}; cmd.m_dst={b/4,b%4};
        cmd.m_cycle1=100; cmd.m_nbytes=128; cmd.m_pac_size=5;
        tree.recordCommand(cmd);
    };
    if (star) for (int i=1;i<16;++i) write(0,i);
    else for (int g=0;g<4;++g) for (int i=0;i<4;++i)
        for (int j=i+1;j<4;++j) write(4*g+i,4*g+j);
    tree.finish();
    std::ifstream input(output); std::stringstream contents;contents<<input.rdbuf();
    const std::string expected=star?"flat_tree 1":"flat_tree 0";
    if (contents.str().find(expected)==std::string::npos)
        throw std::runtime_error("Incorrect locality classification: "+contents.str());
    std::remove(output.c_str());
}
static void profile_wait(bool network) {
    HierSyncTree tree;
    tree.configure(true,1000,10000,4,0,0,"wait-profile.txt",0.5);
    tree.setThreadCount(2);
    InterChiplet::SyncCommand cmd{};
    cmd.m_type=InterChiplet::SC_WRITE;cmd.m_src_thread_id=0;
    cmd.m_src={0,0};cmd.m_dst={0,1};cmd.m_cycle1=100;cmd.m_nbytes=128;cmd.m_pac_size=5;
    tree.recordCommand(cmd);
    tree.setThreadFrozen(0,true,network);
    tree.updateThreadCycle(1,2000);
    tree.noteNetworkProgress(2000);
    if (tree.active()!=network) throw std::runtime_error("Wrong profile wait bound");
    if (tree.threadTime(0)!=100) throw std::runtime_error("Profiling changed simulated timestamp");
    tree.finish();std::remove("wait-profile.txt");
}
int main() {
    profile_wait(false);profile_wait(true);
    check(true); check(false);
    std::cout<<"PASS balanced star falls back, four communicating communities retain hierarchy\n";
}

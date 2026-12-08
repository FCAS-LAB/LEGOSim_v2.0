// Use the production communication-graph partitioner on observed WRITE records.
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include "hier_sync_tree.h"
int main(int argc,char **argv) {
    if(argc!=5)return 2;
    HierSyncTree tree;
    tree.configure(true,1000000000000L,2000000000000L,4,0,0,argv[2],std::atof(argv[4]));
    tree.setThreadCount(16);
    std::ifstream file(argv[1]);std::string line;long long origin=std::atoll(argv[3]);
    while(std::getline(file,line)) {
        if(line.empty())continue;
        std::istringstream input(line);long long t,unused,x,y,dx,dy,size,desc;
        if(!(input>>t>>unused>>x>>y>>dx>>dy>>size>>desc))return 2;
        InterChiplet::SyncCommand cmd{};cmd.m_type=InterChiplet::SC_WRITE;
        cmd.m_src_thread_id=x*4+y;cmd.m_src={x,y};cmd.m_dst={dx,dy};
        cmd.m_cycle1=t-origin;cmd.m_pac_size=size;cmd.m_nbytes=(size-1)*PAC_PAYLOAD_BYTE;
        tree.recordCommand(cmd);
    }
    tree.finish();return 0;
}

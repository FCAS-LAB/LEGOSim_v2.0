// Deterministic payload+network check for independent distributed work dirs.
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>
#include "sync_protocol.h"
#include "pipe_comm.h"
static InterChiplet::SyncCommand response() {
    std::string s;char c;
    while(true){ssize_t n=read(0,&c,1);if(n<0&&errno==EINTR)continue;if(n<=0)throw std::runtime_error("controller EOF");s+=c;if(c=='\n')break;}
    return InterChiplet::parseCmd(s);
}
static InterChiplet::TimeType cycle(InterChiplet::TimeType t) {
    InterChiplet::sendCycleCmd(t);auto r=response();if(r.m_type!=InterChiplet::SC_SYNC)throw std::runtime_error("expected CYCLE SYNC");return r.m_cycle1;
}
int main(int argc,char**argv)try {
    if(argc!=4 && argc!=5)return 2;
    int rank=std::atoi(argv[1]),repeats=std::atoi(argv[2]),bytes=std::atoi(argv[3]);
    const bool timing_first=argc==5 && std::string(argv[4])=="timing-first";
    if(rank<0||rank>=8||repeats<1||bytes<1)return 2;
    InterChiplet::TimeType now=1;int received=0;InterChiplet::PipeComm pipes;
    for(int step=0;step<repeats*6;++step){
        int peer=rank^(1<<((step/2)%3));bool sending=((rank<peer)==(step%2==0));int src=sending?rank:peer,dst=sending?peer:rank;
        now=std::max(now,static_cast<InterChiplet::TimeType>(step+1)*100000);cycle(now);
        InterChiplet::TimeType completed=now;
        if(!sending && timing_first) {
            InterChiplet::sendReadCmd(now,src/2,src%2,dst/2,dst%2,bytes,0);
            auto result=response();if(result.m_type!=InterChiplet::SC_SYNC)throw std::runtime_error("expected early READ SYNC");
            completed=result.m_cycle1;
        }
        if(sending)InterChiplet::sendSendCmd(src/2,src%2,dst/2,dst%2);else InterChiplet::sendReceiveCmd(src/2,src%2,dst/2,dst%2);
        auto r=response();if(r.m_type!=InterChiplet::SC_RESULT||r.m_res_list.size()!=1)throw std::runtime_error("expected pipe RESULT");
        std::vector<unsigned char> data(bytes);
        if(sending)for(int i=0;i<bytes;++i)data[i]=(src*31+step*17+i)%251;
        int done=sending?pipes.write_data(r.m_res_list[0].c_str(),data.data(),bytes):pipes.read_data(r.m_res_list[0].c_str(),data.data(),bytes);
        if(done!=bytes)throw std::runtime_error("short payload transfer");
        if(!sending){for(int i=0;i<bytes;++i)if(data[i]!=(src*31+step*17+i)%251)throw std::runtime_error("payload mismatch");++received;}
        if(sending || !timing_first) {
            if(sending)InterChiplet::sendWriteCmd(now,src/2,src%2,dst/2,dst%2,bytes,0);else InterChiplet::sendReadCmd(now,src/2,src%2,dst/2,dst%2,bytes,0);
            auto complete=response();if(complete.m_type!=InterChiplet::SC_SYNC)throw std::runtime_error("expected network SYNC");
            completed=complete.m_cycle1;
        }
        now=std::max(now,completed)+1;cycle(now);
    }
    std::cout<<"PAYLOAD_PASS rank="<<rank<<" received="<<received<<" bytes="<<bytes<<std::endl;
    return 0;
}catch(const std::exception&e){std::cerr<<"FAIL "<<e.what()<<std::endl;return 1;}

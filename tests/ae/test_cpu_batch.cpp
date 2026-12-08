#include "apis_c.h"
#include "sync_protocol.h"
#include "pipe_comm.h"
#include <cassert>
#include <cerrno>
#include <vector>
#include <cstdlib>

int main(int argc,char **argv) {
    const int sizes[]={193,8193,32769,65539};
    const int xs[]={0,1,1,1},ys[]={1,0,1,2};
    if (argc==2) {
        assert(InterChiplet::sendMessages(0,0,nullptr,0)==1);
        assert(InterChiplet::sendMessages(0,0,nullptr,1)==-1 && errno==EINVAL);
        unsigned char byte=0;
        InterChiplet::RemoteMessage invalid[]={{0,1,&byte,1},{0,1,&byte,1}};
        assert(InterChiplet::sendMessages(0,0,invalid,2)==-1);
        invalid[1].y=2;
        assert(InterChiplet::receiveMessages(0,0,invalid,2)==-1);
        assert(InterChiplet::sendMessages(0,0,invalid,65)==-1);
        for (int round=0;round<2;++round) {
            std::vector<std::vector<unsigned char>> data(4);
            std::vector<InterChiplet::RemoteMessage> messages;
            for (int i=0;i<4;++i) {
                data[i].resize(sizes[i]);
                for (int j=0;j<sizes[i];++j) data[i][j]=(j+17*i+31*round)%251;
                messages.push_back({xs[i],ys[i],data[i].data(),sizes[i]});
            }
            assert(InterChiplet::sendMessages(0,0,messages.data(),4)==1);
            for (auto &d:data) std::fill(d.begin(),d.end(),0);
            assert(InterChiplet::receiveMessages(0,0,messages.data(),4)==1);
            for (int i=0;i<4;++i) for (int j=0;j<sizes[i];++j)
                assert(data[i][j]==static_cast<unsigned char>(((j+17*i+31*round)%251)^0x5a));
            printf("PASS_BATCH round=%d all_payload_bytes_verified\n",round);
        }
    } else {
        int id=std::atoi(argv[2]),x=xs[id],y=ys[id];
        InterChiplet::PipeComm pipes;
        InterChiplet::TimeType cycle=0;
        for (int round=0;round<2;++round) {
            cycle=InterChiplet::readSync(cycle,0,0,x,y,sizes[id],0).m_cycle_resp;
            std::string path=InterChiplet::receiveSync(0,0,x,y);
            std::vector<unsigned char> data(sizes[id]);
            assert(pipes.read_data(path.c_str(),data.data(),sizes[id])==sizes[id]);
            for (int j=0;j<sizes[id];++j) {
                assert(data[j]==(j+17*id+31*round)%251);
                data[j]^=0x5a;
            }
            // Deliberately reorder peer readiness and data publication.
            usleep(20000*(3-id));
            cycle=InterChiplet::writeSync(cycle+1000+id*17,x,y,0,0,sizes[id],0).m_cycle_resp;
            path=InterChiplet::sendSync(x,y,0,0);
            usleep(10000*(id+1));
            assert(pipes.write_data(path.c_str(),data.data(),sizes[id])==sizes[id]);
        }
    }
}

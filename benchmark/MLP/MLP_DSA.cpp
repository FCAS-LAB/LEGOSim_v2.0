#include <cstdint>
#include <cstdlib>
#include <vector>
#include "pipe_comm.h"
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    const int x = std::atoi(argv[1]), y = std::atoi(argv[2]);
    InterChiplet::TimeType now = 0;
    InterChiplet::PipeComm pipes;
    for (;;) {
        int64_t shape[2];
        now = InterChiplet::readSync(now,5,5,x,y,sizeof(shape),0).m_cycle_resp;
        auto file = InterChiplet::receiveSync(5,5,x,y);
        if (pipes.read_data(file.c_str(),shape,sizeof(shape)) != sizeof(shape)) return 1;
        if (shape[0] == -1 && shape[1] == -1) return 0;
        if (shape[0] <= 0 || shape[1] <= 0) return 1;
        std::vector<double> data(shape[0]*shape[1]), result(data.size());
        now = InterChiplet::readSync(now,5,5,x,y,data.size()*sizeof(double),0).m_cycle_resp;
        file = InterChiplet::receiveSync(5,5,x,y);
        if (pipes.read_data(file.c_str(),data.data(),data.size()*sizeof(double)) != data.size()*sizeof(double)) return 1;
        for (int64_t r=0; r<shape[0]; ++r)
            for (int64_t c=0; c<shape[1]; ++c) result[r+c*shape[0]]=data[r*shape[1]+c];
        now = InterChiplet::writeSync(now+1,x,y,5,5,result.size()*sizeof(double),0).m_cycle_resp;
        file = InterChiplet::sendSync(x,y,5,5);
        if (pipes.write_data(file.c_str(),result.data(),result.size()*sizeof(double)) != result.size()*sizeof(double)) return 1;
    }
}

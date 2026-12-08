#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <vector>
#include "apis_c.h"
#include "ResNet-50_schedule.h"
#include "../common/ae_verify.h"

int main(int argc,char **argv) {
    if(argc==4 && std::string(argv[1])=="--generate-input") {
        const int batch=std::atoi(argv[3]);if(batch<1)return 2;
        std::mt19937 generator(1);std::uniform_int_distribution<int> pixel(0,254);
        std::vector<int64_t> image(32*32);std::ofstream file(argv[2],std::ios::binary);
        for(int i=0;i<5*batch;++i){for(auto &v:image)v=pixel(generator)*10000;
            file.write(reinterpret_cast<const char*>(image.data()),image.size()*sizeof(int64_t));}
        return file?0:2;
    }
    if (argc!=4 || std::atoi(argv[3])<1) return 2;
    const int x=std::atoi(argv[1]),y=std::atoi(argv[2]),batch=std::atoi(argv[3]);
#ifdef AE_REPRO
    const int lanes=resnet_domains()?1:AE_RESNET_LANES,original=32,feature=16,final_width=2;
#else
    const int lanes=1,original=4,feature=2,final_width=1;
#endif
    const int total=batch*lanes,values=final_width*final_width*32;
    const int packet=resnet_packet_images(),image_values=original*original;
    std::vector<int64_t> images(total*image_values),image(packet*image_values),
                         resized(packet*feature*feature),output(packet*values),outputs(total*values);
    std::mt19937 generator(1);std::uniform_int_distribution<int> pixel(0,254);
    if(resnet_domains()) {
        std::ifstream file("../resnet_input.bin",std::ios::binary);
        for(int i=0;i<batch;++i){file.seekg((i*5+x)*image_values*sizeof(int64_t));
            file.read(reinterpret_cast<char*>(images.data()+i*image_values),image_values*sizeof(int64_t));}
        if(!file)return 2;
    } else for (auto &value:images) value=pixel(generator)*10000;
    std::ofstream inputs("ae_INPUT.bin",std::ios::binary);
    inputs.write(reinterpret_cast<const char *>(images.data()),images.size()*sizeof(int64_t));
    inputs.close();
    unsigned nonzero=0;bool bounded=true;
    const int waves=(batch+packet-1)/packet,groups=waves*lanes;
    auto group_count=[&](int group) { return std::min(packet,batch-(group/lanes)*packet); };
    auto gather=[&](int group) {
        const int count=group_count(group),lane=group%lanes,start=(group/lanes)*packet;
        InterChiplet::receiveMessage(x,y,resnet_domains()?x:lane,4,output.data(),count*values*sizeof(int64_t));
        for (int j=0;j<count;++j) for (int i=0;i<values;++i) {
            const int64_t value=output[j*values+i];
            nonzero+=value!=0;
            bounded=bounded && value>-100000000LL && value<100000000LL;
            outputs[((start+j)*lanes+lane)*values+i]=value;
        }
        std::cout<<"[CPU] Packet "<<group<<" images="<<count<<" completed!\n";
    };
    // Two packets per lane bound the final FIFO while other lanes run.
    const int window=std::min(groups,2*lanes);
    for (int group=0;group<groups;++group) {
        const int count=group_count(group),lane=group%lanes,start=(group/lanes)*packet;
        for (int j=0;j<count;++j)
            std::copy_n(images.data()+((start+j)*lanes+lane)*image_values,image_values,image.data()+j*image_values);
        const int physical_lane=resnet_domains()?x:lane,cim_x=resnet_domains()?x:1;
        InterChiplet::sendMessage(cim_x,0,x,y,image.data(),count*image_values*sizeof(int64_t));
        if(!resnet_direct()) {
        InterChiplet::receiveMessage(x,y,cim_x,0,resized.data(),count*feature*feature*sizeof(int64_t));
        if(group==0) ae_dump("RESIZED",resized.data(),feature*feature*sizeof(int64_t));
        InterChiplet::sendMessage(physical_lane,1,x,y,resized.data(),count*feature*feature*sizeof(int64_t));
        }
        if (group>=window-1) gather(group-window+1);
    }
    for (int group=groups-window+1;group<groups;++group) gather(group);
    ae_dump("OUTPUT",outputs.data(),outputs.size()*sizeof(int64_t));
#ifdef AE_REPRO
    bounded=bounded && nonzero>0;
#endif
    std::printf("AE_INVARIANTS %s ResNet images=%d values=%zu nonzero=%u\n",bounded?"PASS":"FAIL",total,outputs.size(),nonzero);
    return bounded?0:2;
}

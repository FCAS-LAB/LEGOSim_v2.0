#include <iostream>
#include <vector>
#include <iomanip>
#include <cstdlib>
#include <chrono>
#include <sstream>
#include <random>
#include <cstring>
#include <fstream>
#include <algorithm>
#include "MoE_transport.h"
#include "apis_c.h"
#include "../common/ae_verify.h"

#define SCALE_FACTOR_INT 10000

using namespace InterChiplet;

#ifdef AE_REPRO
const int DRAM_X = 5, DRAM_Y = 4;
#else
const int DRAM_X = 1, DRAM_Y = 1;
#endif
int CPU_X = 1, CPU_Y = 2; 

#define LOG(msg)                                                                                        \
    do {                                                                                                \
        auto now = std::chrono::system_clock::now();                                                    \
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000; \
        std::time_t t = std::chrono::system_clock::to_time_t(now);                                      \
        std::cout << "[CPU][" << std::put_time(std::localtime(&t), "%H:%M:%S") << "."                   \
                  << std::setfill('0') << std::setw(3) << ms.count() << "] " << msg << std::endl;       \
    } while(0)

// DRAM 写辅助函数: 封包写入
void write_dram(unsigned long int addr, int rows, int cols, const std::vector<int>& data) {
    char is_read = 0; // 0 表示写
    unsigned int data_size = 2 * sizeof(int) + data.size() * sizeof(int);
    unsigned int head_sz = sizeof(char) + sizeof(unsigned long int) + sizeof(unsigned int);
    
    std::vector<char> buffer(head_sz + data_size);
    char* ptr = buffer.data();
    
    std::memcpy(ptr, &is_read, sizeof(char)); ptr += sizeof(char);
    std::memcpy(ptr, &addr, sizeof(unsigned long int)); ptr += sizeof(unsigned long int);
    std::memcpy(ptr, &data_size, sizeof(unsigned int)); ptr += sizeof(unsigned int);
    
    std::memcpy(ptr, &rows, sizeof(int)); ptr += sizeof(int);
    std::memcpy(ptr, &cols, sizeof(int)); ptr += sizeof(int);
    if (!data.empty()) {
        std::memcpy(ptr, data.data(), data.size() * sizeof(int));
    }
    
    sendMessage(DRAM_X, DRAM_Y, CPU_X, CPU_Y, buffer.data(), buffer.size());
}

// DRAM 读辅助函数: 分两次读取
void read_dram(unsigned long int addr, int& rows, int& cols, std::vector<int>& data) {
    char is_read = 1; // 1 表示读
    unsigned int head_sz = sizeof(char) + sizeof(unsigned long int) + sizeof(unsigned int);
    
    // 第 1 次请求：获取开头的 8 字节 (rows 和 cols)
    unsigned int size_req1 = 8;
    std::vector<char> req1(head_sz);
    char* ptr = req1.data();
    std::memcpy(ptr, &is_read, sizeof(char)); ptr += sizeof(char);
    std::memcpy(ptr, &addr, sizeof(unsigned long int)); ptr += sizeof(unsigned long int);
    std::memcpy(ptr, &size_req1, sizeof(unsigned int));
    
    sendMessage(DRAM_X, DRAM_Y, CPU_X, CPU_Y, req1.data(), req1.size());
    std::vector<char> resp1(8, 0);
    receiveMessage(CPU_X, CPU_Y, DRAM_X, DRAM_Y, resp1.data(), 8);
    
    rows = *reinterpret_cast<int*>(resp1.data());
    cols = *reinterpret_cast<int*>(resp1.data() + sizeof(int));
    
    // 第 2 次请求：获取包含头信息的全部数据
    { // Always complete both read phases, including an empty matrix.
        // [参数放大修改点]：由于数据变大，需要确保通信的字节不要溢出，使用实际所需的严格大小请求
        unsigned int size_req2 = 8 + rows * cols * sizeof(int);
        std::vector<char> req2(head_sz);
        ptr = req2.data();
        std::memcpy(ptr, &is_read, sizeof(char)); ptr += sizeof(char);
        std::memcpy(ptr, &addr, sizeof(unsigned long int)); ptr += sizeof(unsigned long int);
        std::memcpy(ptr, &size_req2, sizeof(unsigned int));
        
        sendMessage(DRAM_X, DRAM_Y, CPU_X, CPU_Y, req2.data(), req2.size());
        
        // 动态分配足够接回参数的缓冲区
        std::vector<char> resp2(size_req2, 0);
        receiveMessage(CPU_X, CPU_Y, DRAM_X, DRAM_Y, resp2.data(), size_req2);
        
        int* data_ptr = reinterpret_cast<int*>(resp2.data() + 8);
        data.assign(data_ptr, data_ptr + rows * cols);
    }
}


// Native seeded preparation is outside simulator timing, identical in both engines.
std::vector<int> direct_inputs(int batch) {
    std::mt19937 generator(42),gate_generator(42);
    std::uniform_int_distribution<int> token(-10000,10000),weight(-2000,2000);
    std::vector<int> result(batch*16),gate(16*8);
    for(auto &v:gate)v=weight(gate_generator);
    for(int i=0;i<batch;++i) {
        unsigned attempts=0;
        while(true) {
            for(int k=0;k<16;++k)result[i*16+k]=token(generator);
            if(!moe_domains())break;
            std::vector<std::pair<int,int>> scores;
            for(int e=0;e<8;++e){int sum=0;for(int k=0;k<16;++k)sum+=(result[i*16+k]*gate[k*8+e])/10000;scores.emplace_back(sum,e);}
            std::sort(scores.begin(),scores.end(),[](const auto &a,const auto &b){return a.first>b.first;});
            int domain=i/(batch/4);
            if(scores[0].second/2==domain && scores[1].second/2==domain)break;
            if(++attempts>10000000){std::fprintf(stderr,"MoE input rejection limit\n");std::exit(2);}
        }
    }
    return result;
}
int direct_cpu(int argc,char **argv,int batch) {
    if(argc==3 && std::string(argv[1])=="--generate-input") {
        const auto data=direct_inputs(batch);std::ofstream file(argv[2],std::ios::binary);
        file.write(reinterpret_cast<const char*>(data.data()),data.size()*sizeof(int));return file?0:2;
    }
    const int x=std::atoi(argv[1]),y=std::atoi(argv[2]);
    const int domain=moe_domains()?(argc==4?std::atoi(argv[3]):-1):0;
    if(domain<0 || domain>=4 || std::make_pair(x,y)!=moe_cpu(domain))return 2;
    auto nodes=moe_nodes();const int workers=moe_domains()?6:int(nodes.size());
    const int first=moe_domains()?domain*6:0,chunk=batch/int(nodes.size());
    if(batch%int(nodes.size()))return 2;
    std::ifstream file("../moe_input.bin",std::ios::binary);
    std::vector<int> input(workers*chunk*16),output(input.size());
    file.seekg(first*chunk*16*sizeof(int));file.read(reinterpret_cast<char*>(input.data()),input.size()*sizeof(int));
    if(!file)return 2;
    ae_dump("INPUT",input.data(),input.size()*sizeof(int));
    const int micro=moe_microbatch()?std::min(chunk,moe_microbatch()):chunk;
    for(int start=0;start<chunk;start+=micro) {
      const int count=std::min(micro,chunk-start);
      for(int i=0;i<workers;++i){auto xy=nodes[first+i];int info[2]={count,16};
        sendMessage(xy.first,xy.second,x,y,info,sizeof(info));
        sendMessage(xy.first,xy.second,x,y,input.data()+(i*chunk+start)*16,count*16*sizeof(int));
      }
      for(int i=0;i<workers;++i){auto xy=nodes[first+i];int info[2];
        receiveMessage(x,y,xy.first,xy.second,info,sizeof(info));
        if(info[0]!=count || info[1]!=16)return 2;
        receiveMessage(x,y,xy.first,xy.second,output.data()+(i*chunk+start)*16,count*16*sizeof(int));
      }
    }
    ae_dump("OUTPUT",output.data(),output.size()*sizeof(int));
#ifdef AE_REPRO
    ae_info("MoE",16,320);
#else
    ae_info("MoE",16,8);
#endif
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3) { CPU_X = atoi(argv[1]); CPU_Y = atoi(argv[2]); }
    
    LOG("==================================================");
    LOG("   MoE CPU Master Node STARTING                   ");
    LOG("==================================================");

    #ifdef AE_REPRO
    int batch_size = AE_MOE_BATCH;
#elif defined(AE_SMOKE)
    int batch_size = 6;
#else
    int batch_size = 24;
#endif
    if(moe_direct())return direct_cpu(argc,argv,batch_size);
    int in_dim = 16;
    int num_gpus =
#ifdef AE_REPRO
    AE_GPUS;
#else
    6;
#endif

    LOG("Generating initial dummy tokens (Batch: " + std::to_string(batch_size) + ", Dim: " + std::to_string(in_dim) + ")...");
    std::vector<int> x_train_int(batch_size * in_dim);
    std::mt19937 gen(42);
    std::uniform_int_distribution<> dist(-10000, 10000);
    for(size_t i=0; i < x_train_int.size(); ++i) x_train_int[i] = dist(gen);

    ae_dump("INPUT",x_train_int.data(),x_train_int.size()*sizeof(int));
    LOG("Partitioning and Writing input tokens to DRAM...");
    int chunk_size = batch_size / num_gpus;
    for (int i = 0; i < num_gpus; ++i) {
        int start_idx = i * chunk_size;
        int end_idx = (i == num_gpus - 1) ? batch_size : start_idx + chunk_size;
        int current_chunk_size = end_idx - start_idx;
        
        std::vector<int> chunk_data(x_train_int.begin() + start_idx * in_dim, x_train_int.begin() + end_idx * in_dim);
        
        // 依次存入 DRAM 不同的地址 (10, 11, 12 ... 15)
        write_dram(10 + i, current_chunk_size, in_dim, chunk_data);
        LOG("Wrote chunk " + std::to_string(i) + " to Addr " + std::to_string(10 + i));
    }

    LOG("Waiting for GPUs to finish processing...");
    std::vector<int> final_output;
    for (int i = 0; i < num_gpus; i++) {
        int r, c;
        std::vector<int> slice;
        read_dram(3000 + i, r, c, slice); // 按照协议分两次读取各GPU的结果
        if(!slice.empty()) final_output.insert(final_output.end(), slice.begin(), slice.end());
    }

    ae_dump("OUTPUT",final_output.data(),final_output.size()*sizeof(int));
#ifdef AE_REPRO
    ae_info("MoE",in_dim,320);
#elif defined(AE_SMOKE)
    ae_info("MoE",in_dim,8);
#else
    ae_info("MoE",in_dim,160);
#endif
    if (final_output.size()!=x_train_int.size()) return 2;
    LOG("MoE Pass Completed. Final token values collected.");
    LOG("==================================================");
    LOG("   MoE CPU Master Node EXIT SUCCESS               ");
    LOG("==================================================");
    return 0;
}

#include <iostream>
#include <map>
#include <vector>
#include <cmath>
#include <string>
#include <iomanip>
#include <chrono>
#include <sstream>
#include <algorithm>
#include "../../interchiplet/includes/pipe_comm.h"

using namespace InterChiplet;

PipeComm global_pipe_comm;

// 节点坐标定义 (3x3 Mesh)
#ifdef AE_REPRO
const int DRAM_X = 5, DRAM_Y = 4;
#else
const int DRAM_X = 1, DRAM_Y = 1;
#endif
#ifdef AE_REPRO
const int CPU_X = 5, CPU_Y = 5;
#else
const int CPU_X = 1, CPU_Y = 2;
#endif
#ifdef AE_REPRO
const std::vector<std::pair<int, int>> GPU_NODES = AE_GPU_COORDS;
#else
const std::vector<std::pair<int, int>> GPU_NODES = {
    {0, 0}, {0, 1}, {0, 2}, 
    {2, 0}, {2, 1}, 
    {2, 2}
};
#endif

// 内存缓冲区修改为按字节(char)存储，地址使用 unsigned long int
std::map<unsigned long int, std::vector<char>> memory_buffer;

// ================== 新增：访存统计数据结构 ==================
// 结构: phase_name -> node(x,y) -> address -> total_data_size
std::map<std::string, std::map<std::pair<int, int>, std::map<unsigned long int, long long>>> mem_stats;
std::string current_phase_name = ""; // 用于标记当前所处的阶段

#define LOG(msg)                                                                                        \
    do {                                                                                                \
        auto now = std::chrono::system_clock::now();                                                    \
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000; \
        std::time_t t = std::chrono::system_clock::to_time_t(now);                                      \
        std::cout << "[DRAM][" << std::put_time(std::localtime(&t), "%H:%M:%S") << "."                  \
                  << std::setfill('0') << std::setw(3) << ms.count() << "] " << msg << std::endl;       \
    } while(0)

long long unsigned int timeNow = 1;
long long int time_end = 0;
const long long unsigned int true_time = 5000;

// 基础访存响应函数
void dram_access(int accessor_x, int accessor_y) {
    // 首次调用 receiveSync 建立管道连接读取数据
    std::string fileName = receiveSync(accessor_x, accessor_y, DRAM_X, DRAM_Y);

    char is_read;
    unsigned long int addr;
    unsigned int data_size;

    // 1、先读取头部信息，解析出控制信号、地址、数据大小
    global_pipe_comm.read_data(fileName.c_str(), &is_read, sizeof(char));
    global_pipe_comm.read_data(fileName.c_str(), &addr, sizeof(unsigned long int));
    global_pipe_comm.read_data(fileName.c_str(), &data_size, sizeof(unsigned int));

    long long int header_size = sizeof(char) + sizeof(unsigned long int) + sizeof(unsigned int);

    // 统计当前阶段访存数据量 (Payload 数据量)
    if (current_phase_name != "") {
        mem_stats[current_phase_name][{accessor_x, accessor_y}][addr] += data_size;
    }

    if (is_read == 0) {
        // ========== 写操作 (控制信号为0) ==========
        std::vector<char> buf(data_size, 0);
        
        if (data_size > 0) {
            // 2、不需要再次调用receivesync，直接根据得到的数据大小继续读取数据
            global_pipe_comm.read_data(fileName.c_str(), buf.data(), data_size);
        }
        
        // 随后调用 readsync，同步的大小包含 包头 + 数据
        time_end = InterChiplet::readSync(timeNow, accessor_x, accessor_y, DRAM_X, DRAM_Y, header_size + data_size, 0).m_cycle_resp;
        
        // 保存数据到共享内存
        memory_buffer[addr] = buf;
        LOG("WRITTEN Addr " + std::to_string(addr) + " Size " + std::to_string(data_size) + "B from (" + std::to_string(accessor_x) + "," + std::to_string(accessor_y) + ")");
        
    } else {
        // ========== 读操作 (控制信号为1) ==========
        // 3、读操作：先调用 readsync 结束请求指令的读取
        time_end = InterChiplet::readSync(timeNow, accessor_x, accessor_y, DRAM_X, DRAM_Y, header_size, 0).m_cycle_resp;
        timeNow = time_end + true_time; // 推进时间，准备发送

        // 从共享内存中获取请求的数据
        std::vector<char> buf(data_size, 0);
        if (memory_buffer.find(addr) != memory_buffer.end()) {
            size_t copy_size = std::min((size_t)data_size, memory_buffer[addr].size());
            std::copy(memory_buffer[addr].begin(), memory_buffer[addr].begin() + copy_size, buf.begin());
        }

        // 最后调用 writesync 结束发送
        time_end = InterChiplet::writeSync(timeNow, DRAM_X, DRAM_Y, accessor_x, accessor_y, data_size, 0).m_cycle_resp;
        // 调用 sendsync 并发送数据
        std::string sendFileName = InterChiplet::sendSync(DRAM_X, DRAM_Y, accessor_x, accessor_y);
        if (data_size > 0) {
            global_pipe_comm.write_data(sendFileName.c_str(), buf.data(), data_size);
        }
        
        LOG("READ Addr " + std::to_string(addr) + " Size " + std::to_string(data_size) + "B by (" + std::to_string(accessor_x) + "," + std::to_string(accessor_y) + ")");
    }

    // 更新全局时间推进
    timeNow = time_end + true_time;
}

// 打印所有统计信息的函数
void print_memory_statistics() {
    LOG("============= DRAM Access Statistics =============");
    std::vector<std::string> phase_order = {
        "1_门控计算阶段", "2_All2All_Dispatch阶段", "3_专家计算阶段", "4_All2All_Combine阶段", "5_结果输出阶段"
    };

    for (const auto& phase : phase_order) {
        LOG("--------------------------------------------------");
        LOG("Phase: [" + phase.substr(2) + "]"); // 去掉前缀数字
        if (mem_stats[phase].empty()) {
            LOG("  No DRAM access in this phase.");
            continue;
        }

        for (const auto& node_pair : mem_stats[phase]) {
            int x = node_pair.first.first;
            int y = node_pair.first.second;
            std::string node_name = (x == CPU_X && y == CPU_Y) ? "CPU" : "GPU";
            
            for (const auto& addr_pair : node_pair.second) {
                unsigned long int addr = addr_pair.first;
                long long bytes = addr_pair.second;
                LOG("  Node " + node_name + "(" + std::to_string(x) + "," + std::to_string(y) + ") " +
                    "| Address: " + std::to_string(addr) + " | Size: " + std::to_string(bytes) + " Bytes");
            }
        }
    }
    LOG("==================================================");
}

int main(int argc, char** argv) {
    LOG("==================================================");
    LOG("   DRAM Shared Memory Node STARTING at (1,1)      ");
    LOG("==================================================");

#ifdef AE_REPRO
    // Service exactly the same ordered requests as the eight expert pipelines.
    auto access_gpu = [](int rank, int count) {
        while (count--) dram_access(GPU_NODES[rank].first, GPU_NODES[rank].second);
    };
    current_phase_name = "gating";
    for (int i = 0; i < AE_GPUS; ++i) dram_access(CPU_X, CPU_Y);
    for (int i = 0; i < AE_GPUS; ++i) access_gpu(i, 2);
    current_phase_name = "dispatch";
    for (int i = 0; i < AE_GPUS; ++i) access_gpu(i, AE_MOE_GROUPS);
    for (int i = 0; i < AE_GPUS; ++i)
        for (int g = 0; g < AE_MOE_GROUPS; ++g) access_gpu(g * 3, 2);
    current_phase_name = "combine";
    for (int g = 0; g < AE_MOE_GROUPS; ++g) access_gpu(g * 3 + 2, AE_GPUS);
    for (int i = 0; i < AE_GPUS; ++i) access_gpu(i, 2 * AE_MOE_GROUPS);
    current_phase_name = "output";
    for (int i = 0; i < AE_GPUS; ++i) access_gpu(i, 1);
    for (int i = 0; i < AE_GPUS; ++i) { dram_access(CPU_X, CPU_Y); dram_access(CPU_X, CPU_Y); }
#else
    // ==================================================
    // 1. 门控计算阶段 (对应 CPU 写初始数据，GPU 取初始数据)
    // ==================================================
    current_phase_name = "1_门控计算阶段";
    for (int i = 0; i < 6; i++) {
        dram_access(CPU_X, CPU_Y);
    }
    for (int i = 0; i < 6; i++) {
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second); // 请求获取 rows, cols (8 bytes)
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second); // 请求获取 完整数据
    }

    // ==================================================
    // 2. All2All Dispatch阶段
    // ==================================================
    current_phase_name = "2_All2All_Dispatch阶段";
    for (int i = 0; i < 6; i++) {
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second); // 写给 Group 0
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second); // 写给 Group 1
    }
    for (int i = 0; i < 6; i++) {
        // Group 0 的 L1 (Rank 0) 读取
        dram_access(GPU_NODES[0].first, GPU_NODES[0].second); 
        dram_access(GPU_NODES[0].first, GPU_NODES[0].second);
        // Group 1 的 L1 (Rank 3) 读取
        dram_access(GPU_NODES[3].first, GPU_NODES[3].second);
        dram_access(GPU_NODES[3].first, GPU_NODES[3].second);
    }

    // ==================================================
    // 3. 专家计算阶段 (P2P 传输为主)
    // ==================================================
    current_phase_name = "3_专家计算阶段";
    // *在此期间，L1 算完通过 P2P 传给 L2，L2 传给 L3。这段无需经过 DRAM*
    // 因此此阶段不会有 dram_access，输出会显示 No DRAM access。

    // ==================================================
    // 4. All2All Combine阶段
    // ==================================================
    current_phase_name = "4_All2All_Combine阶段";
    for (int i = 0; i < 6; i++) {
        dram_access(GPU_NODES[2].first, GPU_NODES[2].second); // Group 0 的 L3 写出
    }
    for (int i = 0; i < 6; i++) {
        dram_access(GPU_NODES[5].first, GPU_NODES[5].second); // Group 1 的 L3 写出
    }
    for (int i = 0; i < 6; i++) {
        // 读 Group 0_L3 (Rank 2) 返回的数据
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second);
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second);
        
        // 读 Group 1_L3 (Rank 5) 返回的数据
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second);
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second);
    }

    // ==================================================
    // 5. 结果输出阶段
    // ==================================================
    current_phase_name = "5_结果输出阶段";
    for (int i = 0; i < 6; i++) {
        dram_access(GPU_NODES[i].first, GPU_NODES[i].second); // 各个GPU回写最终结果
    }
    for (int i = 0; i < 6; i++) {
        dram_access(CPU_X, CPU_Y); // CPU 读取 rows, cols
        dram_access(CPU_X, CPU_Y); // CPU 读取 完整数据
    }

#endif
    // ==================================================
    // 仿真结束，打印统计结果
    // ==================================================
    current_phase_name = ""; // 结束统计
    print_memory_statistics();

    LOG("==================================================");
    LOG("   DRAM Shared Memory Node EXIT SUCCESS           ");
    LOG("==================================================");
    return 0;
}
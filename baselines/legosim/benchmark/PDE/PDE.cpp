#include <iostream>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>
#include <chrono>

#include "apis_c.h"
#include "PDE_common.h"
#include "../common/ae_verify.h"

#ifdef INTERCHIPLET_HAS_BATCH_MESSAGES
using CpuMessage=InterChiplet::RemoteMessage;
#else
struct CpuMessage { int64_t x,y; void *data; int64_t bytes; };
#endif

int idX, idY;


// 初始化全局网格和源项
// 泊松方程：∇²u = f(x,y) = -2π² sin(πx) sin(πy)
// 解析解：u(x,y) = sin(πx) sin(πy)
void initialize_global_grid(float *u, float *f)
{
    memset(u, 0, GLOBAL_N * GLOBAL_N * sizeof(float));
    for (int i = 0; i < GLOBAL_N; i++)
    {
        for (int j = 0; j < GLOBAL_N; j++)
        {
            float x = i * H;
            float y = j * H;
            f[i * GLOBAL_N + j] = -2.0f * M_PI * M_PI * sinf(M_PI * x) * sinf(M_PI * y);
            // 狄利克雷边界条件：u=0
            if (i == 0 || i == GLOBAL_N - 1 || j == 0 || j == GLOBAL_N - 1)
            {
                u[i * GLOBAL_N + j] = 0.0f;
            }
        }
    }
    std::cout << "CPU: 全局网格初始化完成，大小: " << GLOBAL_N << "×" << GLOBAL_N << std::endl;
    std::cout << "CPU: 求解泊松方程 ∇²u = -2π² sin(πx) sin(πy)" << std::endl;
}

int main(int argc, char **argv)
{
    idX = atoi(argv[1]);
    idY = atoi(argv[2]);
    bool batch=argc>3 && std::strcmp(argv[3],"batch")==0;
#ifndef INTERCHIPLET_HAS_BATCH_MESSAGES
    if (batch) { std::cerr << "Batch API unavailable in this engine" << std::endl; return 2; }
#endif

    std::cout << "CPU: 纯主控节点启动 (" << idX << "," << idY << ")" << std::endl;
    std::cout << "CPU communication=" << (batch ? "batch" : "serial") << std::endl;

    // 初始化全局解和源项
    float *global_u = new float[GLOBAL_N * GLOBAL_N];
    float *global_f = new float[GLOBAL_N * GLOBAL_N];
    initialize_global_grid(global_u, global_f);
    ae_dump("INPUT",global_f,GLOBAL_N*GLOBAL_N*sizeof(float));

    // Prepare the same independent buffers before either dispatch mode.
    std::vector<std::vector<float>> initial(NODE_COUNT);
    std::vector<CpuMessage> outgoing;
    std::cout << "\nCPU: 开始分发子区域数据..." << std::endl;
    for (int node_idx = 0; node_idx < NODE_COUNT; node_idx++)
    {
        int x = node_idx / PDE_DIM;
        int y = node_idx % PDE_DIM;
        if (x == CPU_X && y == CPU_Y)
            continue;

        // 每个子区域包含：u(带边界) + f(内部点)
        initial[node_idx].resize((SUBREGION_N + 2) * (SUBREGION_N + 2) + SUBREGION_N * SUBREGION_N,0.0f);
        float *sub_data=initial[node_idx].data();
        float *sub_u = sub_data;
        float *sub_f = sub_data + (SUBREGION_N + 2) * (SUBREGION_N + 2);

        int start_i = x * SUBREGION_N;
        int start_j = y * SUBREGION_N;

        // 填充子区域u的内部点
        for (int i = 0; i < SUBREGION_N; i++)
        {
            for (int j = 0; j < SUBREGION_N; j++)
            {
                int global_i = start_i + i;
                int global_j = start_j + j;
                sub_u[(i + 1) * (SUBREGION_N + 2) + (j + 1)] = global_u[global_i * GLOBAL_N + global_j];
            }
        }

        // 填充子区域u的外部物理边界
        if (x == 0)
            for (int j = 0; j < SUBREGION_N + 2; j++)
                sub_u[0 * (SUBREGION_N + 2) + j] = 0.0f;
        if (x == PDE_DIM - 1)
            for (int j = 0; j < SUBREGION_N + 2; j++)
                sub_u[(SUBREGION_N + 1) * (SUBREGION_N + 2) + j] = 0.0f;
        if (y == 0)
            for (int i = 0; i < SUBREGION_N + 2; i++)
                sub_u[i * (SUBREGION_N + 2) + 0] = 0.0f;
        if (y == PDE_DIM - 1)
            for (int i = 0; i < SUBREGION_N + 2; i++)
                sub_u[i * (SUBREGION_N + 2) + (SUBREGION_N + 1)] = 0.0f;

        // 填充子区域f的内部点
        for (int i = 0; i < SUBREGION_N; i++)
        {
            for (int j = 0; j < SUBREGION_N; j++)
            {
                int global_i = start_i + i;
                int global_j = start_j + j;
                sub_f[i * SUBREGION_N + j] = global_f[global_i * GLOBAL_N + global_j];
            }
        }

        // 发送子区域数据
        outgoing.push_back({x,y,sub_data,static_cast<int64_t>(initial[node_idx].size()*sizeof(float))});
    }
    auto scatter_start=std::chrono::steady_clock::now();
#ifdef INTERCHIPLET_HAS_BATCH_MESSAGES
    if (batch) {
        if (InterChiplet::sendMessages(idX,idY,outgoing.data(),outgoing.size())<0) return 1;
    } else
#endif
    for (const auto &m:outgoing)
        InterChiplet::sendMessage(m.x,m.y,idX,idY,m.data,m.bytes);
    std::cout << "CPU_COMM scatter_seconds=" << std::chrono::duration<double>(std::chrono::steady_clock::now()-scatter_start).count() << std::endl;
    std::cout << "CPU: 所有子区域数据分发完毕" << std::endl;

    // 迭代求解主循环
    std::cout << "\nCPU: 开始迭代求解..." << std::endl;
    int iter;
#ifdef AE_REPRO
    // Paper AE is a fixed64-step Jacobi solve; neighbor halos provide dependencies.
    iter = MAX_ITERATIONS;
#else
    for (iter = 0; iter < MAX_ITERATIONS; iter++)
    {
        // 收集所有GPU的最大残差
        float global_max_residual = 0.0f;
        for (int node_idx = 0; node_idx < NODE_COUNT; node_idx++)
        {
            int x = node_idx / PDE_DIM;
            int y = node_idx % PDE_DIM;
            if (x == CPU_X && y == CPU_Y)
                continue;

            float residual;
            InterChiplet::receiveMessage(idX, idY, x, y, &residual, sizeof(float));
            if (residual > global_max_residual)
                global_max_residual = residual;
        }

        std::cout << "CPU: 迭代" << iter << "，全局最大残差: " << global_max_residual << std::endl;

        // 判断是否收敛
        bool stop = (global_max_residual < EPSILON);
        if (stop)
        {
            std::cout << "CPU: 残差小于阈值" << EPSILON << "，达到收敛" << std::endl;
        }

        // 向所有GPU发送停止信号
        for (int node_idx = 0; node_idx < NODE_COUNT; node_idx++)
        {
            int x = node_idx / PDE_DIM;
            int y = node_idx % PDE_DIM;
            if (x == CPU_X && y == CPU_Y)
                continue;
            InterChiplet::sendMessage(x, y, idX, idY, &stop, sizeof(bool));
        }

        if (stop)
            break;
    }

#endif
    if (iter == MAX_ITERATIONS)
    {
        std::cout << "CPU: 达到最大迭代次数" << MAX_ITERATIONS << std::endl;
    }

    // 收集所有GPU的最终结果
    std::cout << "\nCPU: 开始收集最终结果..." << std::endl;
    std::vector<std::vector<float>> final_data(NODE_COUNT);
    std::vector<CpuMessage> incoming;
    for (int node_idx=0; node_idx<NODE_COUNT; ++node_idx) {
        int x=node_idx/PDE_DIM,y=node_idx%PDE_DIM;
        if (x==CPU_X && y==CPU_Y) continue;
        final_data[node_idx].resize(SUBREGION_N*SUBREGION_N);
        incoming.push_back({x,y,final_data[node_idx].data(),static_cast<int64_t>(final_data[node_idx].size()*sizeof(float))});
    }
    auto gather_start=std::chrono::steady_clock::now();
#ifdef INTERCHIPLET_HAS_BATCH_MESSAGES
    if (batch) {
        if (InterChiplet::receiveMessages(idX,idY,incoming.data(),incoming.size())<0) return 1;
    } else
#endif
    for (const auto &m:incoming)
        InterChiplet::receiveMessage(idX,idY,m.x,m.y,m.data,m.bytes);
    std::cout << "CPU_COMM gather_seconds=" << std::chrono::duration<double>(std::chrono::steady_clock::now()-gather_start).count() << std::endl;
    for (int node_idx = 0; node_idx < NODE_COUNT; node_idx++)
    {
        int x = node_idx / PDE_DIM;
        int y = node_idx % PDE_DIM;
        if (x == CPU_X && y == CPU_Y)
            continue;

        const float *sub_result=final_data[node_idx].data();

        int start_i = x * SUBREGION_N;
        int start_j = y * SUBREGION_N;
        for (int i = 0; i < SUBREGION_N; i++)
        {
            for (int j = 0; j < SUBREGION_N; j++)
            {
                global_u[(start_i + i) * GLOBAL_N + (start_j + j)] = sub_result[i * SUBREGION_N + j];
            }
        }
        std::cout << "CPU: 已接收节点(" << x << "," << y << ")的结果" << std::endl;
    }
    std::cout << "CPU: 所有结果收集完成" << std::endl;

    // 输出结果验证（中心区域值应接近1.0）
    std::cout << "\nCPU: 泊松方程求解完成！" << std::endl;
    std::cout << "CPU: 中心网格点(" << GLOBAL_N / 2 << "," << GLOBAL_N / 2 << ")的解: "
              << global_u[GLOBAL_N / 2 * GLOBAL_N + GLOBAL_N / 2] << std::endl;
    std::cout << "CPU: 解析解理论值: 1.0" << std::endl;
    std::cout << "CPU: 绝对误差: " << fabsf(global_u[GLOBAL_N / 2 * GLOBAL_N + GLOBAL_N / 2] - 1.0f) << std::endl;

#ifdef AE_REPRO
    ae_dump("OUTPUT",global_u,GLOBAL_N*GLOBAL_N*sizeof(float));
    ae_info("PDE",GLOBAL_N,std::min(iter+1,MAX_ITERATIONS));
#endif
    delete[] global_u;
    delete[] global_f;
    return 0;
}

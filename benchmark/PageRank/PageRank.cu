#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/time.h>

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "apis_cu.h"
#include "cuda_runtime.h"
#include "device_launch_parameters.h"
#include "PageRank_common.h"
#include "../common/host_messages.cuh"

const auto gpu_coords = graph_gpu_coordinates();

// CUDA错误检查宏
#define CUDA_CHECK(err)                                                        \
    if (err != cudaSuccess)                                                    \
    {                                                                          \
        printf("CUDA错误: %s，行号: %d\n", cudaGetErrorString(err), __LINE__); \
        exit(1);                                                               \
    }

// 初始化缓冲区内核
__global__ void init_buffer_kernel(float *d_buffer, int size)
{
    int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= size)
        return;
    d_buffer[idx] = 0.0f;
}

// 计算出链贡献内核
__global__ void compute_contributions_kernel(const float *d_adj, const float *d_pr, float *d_send_buffer)
{
    int j = blockIdx.x * blockDim.x + threadIdx.x;
    if (j >= ROWS_PER_GPU)
        return;

    float pr_j = d_pr[j];
    for (int i = 0; i < N; i++)
    {
        float weight = d_adj[j * N + i];
        if (weight > 0.0f)
        {
            int target_gpu = VERTEX_TO_GPU(i);
            int local_i = LOCAL_VERTEX(i);
            atomicAdd(&d_send_buffer[target_gpu * ROWS_PER_GPU + local_i], pr_j * weight);
        }
    }
}

// 更新PageRank值并计算变化量内核
__global__ void update_pr_kernel(float *d_pr, const float *d_sum_contrib, float *d_delta)
{
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= ROWS_PER_GPU)
        return;

    float new_pr = (1.0f - DAMPING_FACTOR) / N + DAMPING_FACTOR * d_sum_contrib[i];
    float delta = fabs(new_pr - d_pr[i]);
    d_pr[i] = new_pr;
    atomicAdd(d_delta, delta);
}

// 找到当前GPU的全局索引
int find_my_gpu_index(int idX, int idY)
{
    for (int i = 0; i < NUM_GPUS; i++)
    {
        if (gpu_coords[i][0] == idX && gpu_coords[i][1] == idY)
        {
            return i;
        }
    }
    printf("GPU (%d,%d): 错误！未找到对应的GPU索引\n", idX, idY);
    exit(1);
}

bool should_exchange(int gpu_a, int gpu_b)
{
    // Exchange every contribution required by the same generated graph.
    const int group=graph_community_gpus();
    return gpu_a / group == gpu_b / group;
}

int main(int argc, char **argv)
{
    int idX = atoi(argv[1]);
    int idY = atoi(argv[2]);
    int my_gpu_index = find_my_gpu_index(idX, idY);
    const auto cpu=graph_cpu_coordinates(my_gpu_index);

    printf("GPU (%d,%d): 启动成功，全局索引: %d\n", idX, idY, my_gpu_index);
    printf("GPU (%d,%d): 负责行范围: %d-%d\n",
           idX, idY, GLOBAL_VERTEX(my_gpu_index, 0), GLOBAL_VERTEX(my_gpu_index, ROWS_PER_GPU - 1));

    // 分配GPU内存
    float *d_adj;         // 本地邻接矩阵行：ROWS_PER_GPU × N
    float *d_pr;          // 本地PageRank值：ROWS_PER_GPU
    float *d_send_buffer; // 发送缓冲区：NUM_GPUS × ROWS_PER_GPU
    float *d_sum_contrib; // 入链贡献总和：ROWS_PER_GPU
    float *d_delta;       // 本地变化量

    CUDA_CHECK(cudaMalloc((void **)&d_adj, ROWS_PER_GPU * N * sizeof(float)));
    CUDA_CHECK(cudaMalloc((void **)&d_pr, ROWS_PER_GPU * sizeof(float)));
    CUDA_CHECK(cudaMalloc((void **)&d_send_buffer, NUM_GPUS * ROWS_PER_GPU * sizeof(float)));
    CUDA_CHECK(cudaMalloc((void **)&d_sum_contrib, ROWS_PER_GPU * sizeof(float)));
    CUDA_CHECK(cudaMalloc((void **)&d_delta, sizeof(float)));

    printf("GPU (%d,%d): GPU内存分配成功\n", idX, idY);

    // 接收CPU发送的邻接矩阵行
    receiveMessage(idX, idY, cpu[0], cpu[1], d_adj, ROWS_PER_GPU * N * sizeof(float));
    printf("GPU (%d,%d): 已接收邻接矩阵行数据\n", idX, idY);

    // 初始化PageRank值为1/N
    float initial_pr = 1.0f / N;
    // The same initial vector in one transfer instead of one API per vertex.
    std::vector<float> initial_rank(ROWS_PER_GPU,initial_pr);
    CUDA_CHECK(cudaMemcpy(d_pr,initial_rank.data(),ROWS_PER_GPU*sizeof(float),cudaMemcpyHostToDevice));
    printf("GPU (%d,%d): PageRank值初始化完成\n", idX, idY);

    // 内核配置
    int threads_per_block = 128;
    int blocks_per_row = (ROWS_PER_GPU + threads_per_block - 1) / threads_per_block;
    int blocks_per_buffer = (NUM_GPUS * ROWS_PER_GPU + threads_per_block - 1) / threads_per_block;

    // 迭代计算
    printf("GPU (%d,%d): 开始PageRank迭代计算\n", idX, idY);
    int iter;
    for (iter = 0; iter < graph_iterations(); iter++)
    {
        printf("\nGPU (%d,%d): ====== 第%d次迭代开始 ======\n", idX, idY, iter);

        // 1. 初始化发送缓冲区
        init_buffer_kernel<<<blocks_per_buffer, threads_per_block>>>(d_send_buffer, NUM_GPUS * ROWS_PER_GPU);
        CUDA_CHECK(cudaGetLastError());
        CUDA_CHECK(cudaDeviceSynchronize());

        // 2. 计算本地顶点的出链贡献
        compute_contributions_kernel<<<blocks_per_row, threads_per_block>>>(d_adj, d_pr, d_send_buffer);
        CUDA_CHECK(cudaGetLastError());
        CUDA_CHECK(cudaDeviceSynchronize());
        printf("GPU (%d,%d): 出链贡献计算完成\n", idX, idY);

        // 3. 初始化贡献总和缓冲区
        init_buffer_kernel<<<blocks_per_row, threads_per_block>>>(d_sum_contrib, ROWS_PER_GPU);
        CUDA_CHECK(cudaGetLastError());
        CUDA_CHECK(cudaDeviceSynchronize());

        // 4. 🔥 修复：跨GPU通信（按索引对交换消息）
        printf("GPU (%d,%d): 开始跨GPU通信\n", idX, idY);
        float h_send_buffer[NUM_GPUS][ROWS_PER_GPU];
        CUDA_CHECK(cudaMemcpy(h_send_buffer, d_send_buffer,
                              NUM_GPUS * ROWS_PER_GPU * sizeof(float), cudaMemcpyDeviceToHost));

        // 先累加本地贡献
        float h_sum_contrib[ROWS_PER_GPU] = {0.0f};
        for (int i = 0; i < ROWS_PER_GPU; i++)
        {
            h_sum_contrib[i] += h_send_buffer[my_gpu_index][i];
        }

        // 按索引对通信，每对GPU只交换一次消息
        for (int g1 = 0; g1 < NUM_GPUS; g1++)
        {
            for (int g2 = g1 + 1; g2 < NUM_GPUS; g2++)
            {
                if (!should_exchange(g1, g2))
                    continue;

                if (my_gpu_index == g1)
                {
                    // 我是g1：先发送给g2，再接收g2的
                    int target_x = gpu_coords[g2][0];
                    int target_y = gpu_coords[g2][1];
                    float h_recv[ROWS_PER_GPU];

                    sendHostMessage(target_x, target_y, idX, idY,
                                h_send_buffer[g2], ROWS_PER_GPU * sizeof(float));
                    receiveHostMessage(idX, idY, target_x, target_y,
                                   h_recv, ROWS_PER_GPU * sizeof(float));

                    for (int i = 0; i < ROWS_PER_GPU; i++)
                    {
                        h_sum_contrib[i] += h_recv[i];
                    }
                }
                else if (my_gpu_index == g2)
                {
                    // 我是g2：先接收g1的，再发送给g1
                    int target_x = gpu_coords[g1][0];
                    int target_y = gpu_coords[g1][1];
                    float h_recv[ROWS_PER_GPU];

                    receiveHostMessage(idX, idY, target_x, target_y,
                                   h_recv, ROWS_PER_GPU * sizeof(float));
                    sendHostMessage(target_x, target_y, idX, idY,
                                h_send_buffer[g1], ROWS_PER_GPU * sizeof(float));

                    for (int i = 0; i < ROWS_PER_GPU; i++)
                    {
                        h_sum_contrib[i] += h_recv[i];
                    }
                }
            }
        }

        // 将贡献总和复制回GPU
        CUDA_CHECK(cudaMemcpy(d_sum_contrib, h_sum_contrib,
                              ROWS_PER_GPU * sizeof(float), cudaMemcpyHostToDevice));
        printf("GPU (%d,%d): 跨GPU通信完成\n", idX, idY);

        // 5. 初始化变化量
        float zero = 0.0f;
        CUDA_CHECK(cudaMemcpy(d_delta, &zero, sizeof(float), cudaMemcpyHostToDevice));

        // 6. 更新PageRank值并计算变化量
        update_pr_kernel<<<blocks_per_row, threads_per_block>>>(d_pr, d_sum_contrib, d_delta);
        CUDA_CHECK(cudaGetLastError());
        CUDA_CHECK(cudaDeviceSynchronize());

#ifndef AE_REPRO
        // 7. 发送变化量给CPU
        float delta;
        CUDA_CHECK(cudaMemcpy(&delta, d_delta, sizeof(float), cudaMemcpyDeviceToHost));
        sendHostMessage(0, 0, idX, idY, &delta, sizeof(float));
        printf("GPU (%d,%d): 本地变化量: %f\n", idX, idY, delta);

        // 8. 接收CPU的停止信号
        bool stop;
        receiveHostMessage(idX, idY, 0, 0, &stop, sizeof(bool));
        if (stop)
        {
            printf("GPU (%d,%d): 收到收敛信号，停止迭代\n", idX, idY);
            break;
        }
#endif
    }

    printf("\nGPU (%d,%d): PageRank计算完成，共迭代%d次\n", idX, idY, iter + 1);

    // 发送最终PageRank结果给CPU
    printf("GPU (%d,%d): 发送最终结果到CPU\n", idX, idY);
    float h_pr[ROWS_PER_GPU];
    CUDA_CHECK(cudaMemcpy(h_pr, d_pr, ROWS_PER_GPU * sizeof(float), cudaMemcpyDeviceToHost));
    sendHostMessage(cpu[0], cpu[1], idX, idY, h_pr, ROWS_PER_GPU * sizeof(float));
    printf("GPU (%d,%d): 结果发送完成\n", idX, idY);

    // 释放资源
    CUDA_CHECK(cudaFree(d_adj));
    CUDA_CHECK(cudaFree(d_pr));
    CUDA_CHECK(cudaFree(d_send_buffer));
    CUDA_CHECK(cudaFree(d_sum_contrib));
    CUDA_CHECK(cudaFree(d_delta));

    printf("GPU (%d,%d): 资源释放完成，正常退出\n", idX, idY);
    return 0;
}

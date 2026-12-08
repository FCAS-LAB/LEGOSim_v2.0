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
#include "BFS_common.h"

// GPU坐标数组（与common.h中的GPU_COORDS一致）
const auto gpu_coords = bfs_gpu_coordinates();

__device__ int d_gpu_index;
__device__ int d_global_start;
__device__ int d_global_end;

// 根据全局顶点ID找到对应的GPU索引
__device__ int find_gpu_index(int global_id)
{
    return GLOBAL_TO_GPU_INDEX(global_id);
}

// BFS内核：处理本地顶点，生成本地前沿和远程前沿
__global__ void bfs_process_kernel(const int *d_edge_counts, const int *d_adj_list,
                                   int *d_distances, const int *d_local_frontier, int *d_next_frontier,
                                   int *d_remote_frontiers, int *d_remote_counts,
                                   int current_level)
{
    int local_vertex = blockIdx.x * blockDim.x + threadIdx.x;

    if (local_vertex >= VERTICES_PER_GPU || !d_local_frontier[local_vertex])
        return;

    // Read this BFS level only; discoveries enter the next frontier.

    // 计算当前顶点的邻接表起始位置
    int start_idx = 0;
    for (int i = 0; i < local_vertex; i++)
    {
        start_idx += d_edge_counts[i];
    }

    // 遍历所有邻居
    for (int k = 0; k < d_edge_counts[local_vertex]; k++)
    {
        int neighbor_global = d_adj_list[start_idx + k];

        // 检查邻居是否在本地
        if (neighbor_global >= d_global_start && neighbor_global <= d_global_end)
        {
            // 本地邻居：直接在本地处理
            int neighbor_local = GLOBAL_TO_LOCAL(neighbor_global);
            if (atomicCAS(&d_distances[neighbor_local], -1, current_level) == -1)
            {
                d_next_frontier[neighbor_local] = 1;
            }
        }
        else
        {
            // 远程邻居：添加到对应GPU的远程前沿数组
            int target_gpu_idx = find_gpu_index(neighbor_global);

            int count = atomicAdd(&d_remote_counts[target_gpu_idx], 1);
            if (count < MAX_REMOTE_FRONTIER)
            {
                d_remote_frontiers[target_gpu_idx * MAX_REMOTE_FRONTIER + count] = neighbor_global;
            }
        }
    }
}

// 合并远程前沿到本地前沿
__global__ void merge_remote_frontier_kernel(int *d_distances, int *d_local_frontier,
                                             const int *d_remote_frontier, int remote_count,
                                             int current_level)
{
    int idx = blockIdx.x * blockDim.x + threadIdx.x;

    if (idx >= remote_count)
        return;

    int global_id = d_remote_frontier[idx];
    int local_id = GLOBAL_TO_LOCAL(global_id);

    if (atomicCAS(&d_distances[local_id], -1, current_level) == -1)
    {
        d_local_frontier[local_id] = 1;
    }
}

// 找到当前GPU的索引
int find_my_gpu_index(int idX, int idY)
{
    for (int i = 0; i < NUM_GPUS; i++)
    {
        if (gpu_coords[i][0] == idX && gpu_coords[i][1] == idY)
        {
            return i;
        }
    }
    return -1; // 不应该到达这里
}

bool should_exchange(int gpu_a, int gpu_b)
{
    if(bfs_domains() && gpu_a/6!=gpu_b/6)return false;
    int dx = abs(gpu_coords[gpu_a][0] - gpu_coords[gpu_b][0]);
    int dy = abs(gpu_coords[gpu_a][1] - gpu_coords[gpu_b][1]);
    return dx + dy <= 1;
}

int main(int argc, char **argv)
{
    int idX = atoi(argv[1]);
    int idY = atoi(argv[2]);
    int my_gpu_index = find_my_gpu_index(idX, idY);
    if(my_gpu_index<0)return 2;
    const auto cpu=bfs_cpu_coordinates(my_gpu_index);
    const int source=bfs_domains()?(my_gpu_index/6)*6*VERTICES_PER_GPU:SOURCE_VERTEX;
    int global_start = LOCAL_TO_GLOBAL(my_gpu_index, 0);
    int global_end = global_start + VERTICES_PER_GPU - 1;

    printf("GPU (%d,%d): 启动，索引: %d，负责顶点 %d-%d\n",
           idX, idY, my_gpu_index, global_start, global_end);

    // 直接接收数据到设备内存
    int *d_edge_counts;
    cudaMalloc((void **)&d_edge_counts, VERTICES_PER_GPU * sizeof(int));
    receiveMessage(idX, idY, cpu[0], cpu[1], d_edge_counts, VERTICES_PER_GPU * sizeof(int));

    // 将边数数组复制到主机内存计算总边数
    std::vector<int> h_edge_counts(VERTICES_PER_GPU);
    cudaMemcpy(h_edge_counts.data(), d_edge_counts,
               VERTICES_PER_GPU * sizeof(int), cudaMemcpyDeviceToHost);

    // 计算总边数
    int total_edges = 0;
    for (int count : h_edge_counts)
    {
        total_edges += count;
    }

    printf("GPU (%d,%d): 已接收边数数组，总边数: %d\n", idX, idY, total_edges);

    // 分配邻接表数据的设备内存
    int *d_adj_list;
    cudaMalloc((void **)&d_adj_list, total_edges * sizeof(int));
    receiveMessage(idX, idY, cpu[0], cpu[1], d_adj_list, total_edges * sizeof(int));

    printf("GPU (%d,%d): 已接收邻接表数据\n", idX, idY);

    // 分配其他GPU内存
    int *d_distances, *d_local_frontier, *d_next_frontier;
    int *d_remote_frontiers, *d_remote_counts;

    cudaMalloc((void **)&d_distances, VERTICES_PER_GPU * sizeof(int));
    cudaMalloc((void **)&d_local_frontier, VERTICES_PER_GPU * sizeof(int));
    cudaMalloc((void **)&d_next_frontier, VERTICES_PER_GPU * sizeof(int));
    cudaMalloc((void **)&d_remote_frontiers, NUM_GPUS * MAX_REMOTE_FRONTIER * sizeof(int));
    cudaMalloc((void **)&d_remote_counts, NUM_GPUS * sizeof(int));

    // 设置全局变量
    cudaMemcpyToSymbol(d_gpu_index, &my_gpu_index, sizeof(int));
    cudaMemcpyToSymbol(d_global_start, &global_start, sizeof(int));
    cudaMemcpyToSymbol(d_global_end, &global_end, sizeof(int));

    // 初始化距离数组和前沿
    std::vector<int> h_distances(VERTICES_PER_GPU, -1);
    std::vector<int> h_local_frontier(VERTICES_PER_GPU, 0);

    // 检查源顶点是否在本地
    if (source >= global_start && source <= global_end)
    {
        int local_source = GLOBAL_TO_LOCAL(source);
        h_distances[local_source] = 0;
        h_local_frontier[local_source] = 1;
        printf("GPU (%d,%d): 源顶点在本地，本地编号: %d\n", idX, idY, local_source);
    }

    cudaMemcpy(d_distances, h_distances.data(),
               VERTICES_PER_GPU * sizeof(int), cudaMemcpyHostToDevice);
    cudaMemcpy(d_local_frontier, h_local_frontier.data(),
               VERTICES_PER_GPU * sizeof(int), cudaMemcpyHostToDevice);

    // 主机端远程前沿计数
    std::vector<int> h_remote_counts(NUM_GPUS, 0);
    int *d_remote_count;
    cudaMalloc((void **)&d_remote_count, sizeof(int));
    int *d_recv_count;
    cudaMalloc((void **)&d_recv_count, sizeof(int));
    int *d_global_frontier_size;
    cudaMalloc((void **)&d_global_frontier_size, sizeof(int));

    // 执行BFS
    int current_level = 1;
    int global_frontier_size;

    do
    {
        // 重置远程前沿
        cudaMemset(d_remote_frontiers, 0, NUM_GPUS * MAX_REMOTE_FRONTIER * sizeof(int));
        cudaMemset(d_remote_counts, 0, NUM_GPUS * sizeof(int));

        // 阶段1：处理本地前沿
        cudaMemset(d_next_frontier, 0, VERTICES_PER_GPU * sizeof(int));
        bfs_process_kernel<<<(VERTICES_PER_GPU+255)/256, 256>>>(d_edge_counts, d_adj_list,
                                                    d_distances, d_local_frontier, d_next_frontier,
                                                    d_remote_frontiers, d_remote_counts,
                                                    current_level);
        cudaDeviceSynchronize();
        std::swap(d_local_frontier,d_next_frontier);

        // 复制远程前沿计数到主机
        cudaMemcpy(h_remote_counts.data(), d_remote_counts,
                   NUM_GPUS * sizeof(int), cudaMemcpyDeviceToHost);

        // 阶段2：GPU之间交换远程前沿
        int local_frontier_size = 0;
        for (int peer_gpu_idx = 0; peer_gpu_idx < NUM_GPUS; peer_gpu_idx++)
        {
            if (peer_gpu_idx == my_gpu_index)
                continue;
            if (!should_exchange(my_gpu_index, peer_gpu_idx))
                continue;

            int peer_x = gpu_coords[peer_gpu_idx][0];
            int peer_y = gpu_coords[peer_gpu_idx][1];

            if (my_gpu_index < peer_gpu_idx)
            {
                // 我索引小：我先发送，对方后发送
                if (h_remote_counts[peer_gpu_idx] > 0)
                {
                    cudaMemcpy(d_remote_count, &h_remote_counts[peer_gpu_idx],
                               sizeof(int), cudaMemcpyHostToDevice);
                    sendMessage(peer_x, peer_y, idX, idY, d_remote_count, sizeof(int));

                    sendMessage(peer_x, peer_y, idX, idY,
                                d_remote_frontiers + peer_gpu_idx * MAX_REMOTE_FRONTIER,
                                h_remote_counts[peer_gpu_idx] * sizeof(int));
                }
                else
                {
                    int zero = 0;
                    cudaMemcpy(d_remote_count, &zero, sizeof(int), cudaMemcpyHostToDevice);
                    sendMessage(peer_x, peer_y, idX, idY, d_remote_count, sizeof(int));
                }

                // 接收对方的消息
                receiveMessage(idX, idY, peer_x, peer_y, d_recv_count, sizeof(int));
                int remote_count;
                cudaMemcpy(&remote_count, d_recv_count, sizeof(int), cudaMemcpyDeviceToHost);

                if (remote_count > 0)
                {
                    int *d_remote_frontier;
                    cudaMalloc((void **)&d_remote_frontier, remote_count * sizeof(int));
                    receiveMessage(idX, idY, peer_x, peer_y, d_remote_frontier,
                                   remote_count * sizeof(int));

                    merge_remote_frontier_kernel<<<(remote_count+255)/256, 256>>>(d_distances, d_local_frontier,
                                                                      d_remote_frontier, remote_count,
                                                                      current_level);
                    cudaDeviceSynchronize();

                    cudaFree(d_remote_frontier);

                }
            }
            else
            {
                // 我索引大：我先接收，对方后发送
                receiveMessage(idX, idY, peer_x, peer_y, d_recv_count, sizeof(int));
                int remote_count;
                cudaMemcpy(&remote_count, d_recv_count, sizeof(int), cudaMemcpyDeviceToHost);

                if (remote_count > 0)
                {
                    int *d_remote_frontier;
                    cudaMalloc((void **)&d_remote_frontier, remote_count * sizeof(int));
                    receiveMessage(idX, idY, peer_x, peer_y, d_remote_frontier,
                                   remote_count * sizeof(int));

                    merge_remote_frontier_kernel<<<(remote_count+255)/256, 256>>>(d_distances, d_local_frontier,
                                                                      d_remote_frontier, remote_count,
                                                                      current_level);
                    cudaDeviceSynchronize();

                    cudaFree(d_remote_frontier);

                }

                // 发送我的消息
                if (h_remote_counts[peer_gpu_idx] > 0)
                {
                    cudaMemcpy(d_remote_count, &h_remote_counts[peer_gpu_idx],
                               sizeof(int), cudaMemcpyHostToDevice);
                    sendMessage(peer_x, peer_y, idX, idY, d_remote_count, sizeof(int));

                    sendMessage(peer_x, peer_y, idX, idY,
                                d_remote_frontiers + peer_gpu_idx * MAX_REMOTE_FRONTIER,
                                h_remote_counts[peer_gpu_idx] * sizeof(int));
                }
                else
                {
                    int zero = 0;
                    cudaMemcpy(d_remote_count, &zero, sizeof(int), cudaMemcpyHostToDevice);
                    sendMessage(peer_x, peer_y, idX, idY, d_remote_count, sizeof(int));
                }
            }
        }

        // 计算本地前沿大小
        cudaMemcpy(h_local_frontier.data(), d_local_frontier,
                   VERTICES_PER_GPU * sizeof(int), cudaMemcpyDeviceToHost);

        int my_frontier_size = 0;
        for (int i = 0; i < VERTICES_PER_GPU; i++)
        {
            if (h_local_frontier[i])
                my_frontier_size++;
        }
        local_frontier_size += my_frontier_size;

        printf("GPU (%d,%d): 第 %d 轮，本地前沿: %d\n",
               idX, idY, current_level, local_frontier_size);

        // ====================== 核心修复：全局同步退出机制 ======================
        // 步骤1：将我的前沿大小发送给CPU
        cudaMemcpy(d_remote_count, &local_frontier_size, sizeof(int), cudaMemcpyHostToDevice);
        sendMessage(cpu[0], cpu[1], idX, idY, d_remote_count, sizeof(int));

        // 步骤2：接收CPU广播的全局前沿大小
        receiveMessage(idX, idY, cpu[0], cpu[1], d_global_frontier_size, sizeof(int));
        cudaMemcpy(&global_frontier_size, d_global_frontier_size, sizeof(int), cudaMemcpyDeviceToHost);

        printf("GPU (%d,%d): 第 %d 轮，全局前沿: %d\n",
               idX, idY, current_level, global_frontier_size);

        current_level++;
    } while (global_frontier_size > 0 && current_level <= TOTAL_VERTICES);

    printf("GPU (%d,%d): BFS完成，共迭代 %d 轮\n", idX, idY, current_level - 1);

    // 直接发送设备内存中的结果给CPU
    sendMessage(cpu[0], cpu[1], idX, idY, d_distances, VERTICES_PER_GPU * sizeof(int));

    // 释放GPU内存
    cudaFree(d_edge_counts);
    cudaFree(d_adj_list);
    cudaFree(d_distances);
    cudaFree(d_local_frontier);
    cudaFree(d_next_frontier);
    cudaFree(d_remote_frontiers);
    cudaFree(d_remote_counts);
    cudaFree(d_remote_count);
    cudaFree(d_recv_count);
    cudaFree(d_global_frontier_size);

    return 0;
}

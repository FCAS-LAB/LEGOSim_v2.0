#include <fstream>
#include <iostream>
#include <vector>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <cstring>
#include <queue>

#include "apis_c.h"
#include "BFS_common.h"
#include "../common/ae_verify.h"

int idX, idY;

// GPU坐标数组（与common.h中的GPU_COORDS完全一致）
const auto gpu_coords = bfs_gpu_coordinates();

bool should_exchange(int gpu_a, int gpu_b)
{
    if(bfs_domains() && gpu_a/6!=gpu_b/6)return false;
    int dx = abs(gpu_coords[gpu_a][0] - gpu_coords[gpu_b][0]);
    int dy = abs(gpu_coords[gpu_a][1] - gpu_coords[gpu_b][1]);
    return dx + dy <= 1;
}

// 生成随机稀疏有向图（边密度约5%，每个顶点最多MAX_EDGES_PER_VERTEX条边）
void generate_sparse_graph(std::vector<std::vector<int>> &adj_list)
{
    srand(1);
    int total_edges = 0;

    for (int i = 0; i < TOTAL_VERTICES; i++)
    {
        adj_list[i].reserve(MAX_EDGES_PER_VERTEX);
        int src_gpu = GLOBAL_TO_GPU_INDEX(i);
        std::vector<int> candidate_gpus;
        for (int gpu_idx = 0; gpu_idx < NUM_GPUS; gpu_idx++)
        {
            if (gpu_idx == src_gpu || should_exchange(src_gpu, gpu_idx))
            {
                candidate_gpus.push_back(gpu_idx);
            }
        }

        while (adj_list[i].size() < MAX_EDGES_PER_VERTEX)
        {
            int dst_gpu = candidate_gpus[rand() % candidate_gpus.size()];
            int j = LOCAL_TO_GLOBAL(dst_gpu, rand() % VERTICES_PER_GPU);
            if (i != j && std::find(adj_list[i].begin(), adj_list[i].end(), j) == adj_list[i].end())
            {
                adj_list[i].push_back(j);
                total_edges++;
            }
        }
    }

    std::cout << "CPU: 稀疏图生成完成" << std::endl;
    std::cout << "CPU: 总顶点数: " << TOTAL_VERTICES << std::endl;
    std::cout << "CPU: 总边数: " << total_edges << std::endl;
    std::cout << "CPU: 平均每个顶点边数: " << (double)total_edges / TOTAL_VERTICES << std::endl;
}

// 将邻接表按GPU索引划分（每个GPU负责连续的VERTICES_PER_GPU个顶点）
void split_adjacency_list(const std::vector<std::vector<int>> &adj_list,
                          std::vector<std::vector<int>> &sub_adj_lists,
                          std::vector<std::vector<int>> &sub_edge_counts)
{
    for (int gpu_idx = 0; gpu_idx < NUM_GPUS; gpu_idx++)
    {
        int start_vertex = LOCAL_TO_GLOBAL(gpu_idx, 0);
        int end_vertex = LOCAL_TO_GLOBAL(gpu_idx, VERTICES_PER_GPU - 1);

        sub_edge_counts[gpu_idx].resize(VERTICES_PER_GPU);
        sub_adj_lists[gpu_idx].clear();

        int gpu_total_edges = 0;
        for (int k = 0; k < VERTICES_PER_GPU; k++)
        {
            int global_vertex = start_vertex + k;
            sub_edge_counts[gpu_idx][k] = adj_list[global_vertex].size();
            gpu_total_edges += adj_list[global_vertex].size();

            for (int neighbor : adj_list[global_vertex])
            {
                sub_adj_lists[gpu_idx].push_back(neighbor);
            }
        }

        std::cout << "CPU: GPU " << gpu_idx << " (" << gpu_coords[gpu_idx][0] << "," << gpu_coords[gpu_idx][1]
                  << ") 负责顶点 " << start_vertex << "-" << end_vertex
                  << "，本地边数: " << gpu_total_edges << std::endl;
    }
}

bool write_graph(const char *name, const std::vector<std::vector<int>> &graph)
{
    std::ofstream file(name, std::ios::binary);
    for (const auto &edges : graph) {
        int count = edges.size();
        file.write(reinterpret_cast<const char *>(&count), sizeof(int));
        file.write(reinterpret_cast<const char *>(edges.data()), count*sizeof(int));
    }
    return static_cast<bool>(file);
}

int main(int argc, char **argv)
{
    if (argc == 3 && std::string(argv[1]) == "--generate-input") {
        std::vector<std::vector<int>> graph(TOTAL_VERTICES);
        generate_sparse_graph(graph);
        return write_graph(argv[2], graph) ? 0 : 2;
    }
    idX = atoi(argv[1]);
    idY = atoi(argv[2]);
    if(bfs_domains() && (NUM_GPUS!=24||idX<0||idX>2||idX%2||idY<0||idY>4||idY%4))return 2;
    const int domain=bfs_domains()?2*(idX/2)+idY/4:0;
    const int first=bfs_domains()?domain*6:0,last=bfs_domains()?first+6:NUM_GPUS;
    const int source=bfs_domains()?first*VERTICES_PER_GPU:SOURCE_VERTEX;

    std::cout << "CPU: 主控进程启动 (" << idX << "," << idY << ")" << std::endl;

    // 初始化稀疏邻接表
    std::vector<std::vector<int>> adj_list(TOTAL_VERTICES);
#ifdef AE_REPRO
    std::ifstream input("../bfs_input.bin", std::ios::binary);
    for (auto &edges : adj_list) {
        int count = -1;
        input.read(reinterpret_cast<char *>(&count), sizeof(int));
        if (!input || count < 0 || count > MAX_EDGES_PER_VERTEX) {
            std::cerr << "Invalid pre-generated BFS input" << std::endl;
            return 2;
        }
        edges.resize(count);
        input.read(reinterpret_cast<char *>(edges.data()), count*sizeof(int));
        if (!input) return 2;
        for (int vertex : edges) if (vertex < 0 || vertex >= TOTAL_VERTICES) return 2;
    }
    if (input.peek() != std::char_traits<char>::eof()) return 2;
#else
    generate_sparse_graph(adj_list);
#endif
    if (!write_graph("ae_INPUT.bin", adj_list)) return 2;

    // 划分子邻接表
    std::vector<std::vector<int>> sub_adj_lists(NUM_GPUS);
    std::vector<std::vector<int>> sub_edge_counts(NUM_GPUS);
    split_adjacency_list(adj_list, sub_adj_lists, sub_edge_counts);

    // 按GPU索引顺序发送子图数据给所有GPU
    std::cout << "\nCPU: 开始发送数据到GPU..." << std::endl;
    for (int gpu_idx = first; gpu_idx < last; gpu_idx++)
    {
        int target_x = gpu_coords[gpu_idx][0];
        int target_y = gpu_coords[gpu_idx][1];

        // 先发送每个顶点的边数数组
        InterChiplet::sendMessage(target_x, target_y, idX, idY,
                                  sub_edge_counts[gpu_idx].data(),
                                  VERTICES_PER_GPU * sizeof(int));

        // 再发送邻接表数据
        int total_edges = sub_adj_lists[gpu_idx].size();
        InterChiplet::sendMessage(target_x, target_y, idX, idY,
                                  sub_adj_lists[gpu_idx].data(),
                                  total_edges * sizeof(int));

        std::cout << "CPU: 已完成GPU " << gpu_idx << " 的数据发送" << std::endl;
    }
    std::cout << "CPU: 所有子图数据已发送到GPU" << std::endl;

    // ====================== 核心修复：全局同步循环 ======================
    std::cout << "\nCPU: 开始BFS全局同步..." << std::endl;
    int current_level = 1;

    while (true)
    {
        // 接收所有GPU的前沿大小
        std::vector<int> gpu_frontier_sizes(NUM_GPUS, 0);
        int global_frontier_size = 0;

        for (int gpu_idx = first; gpu_idx < last; gpu_idx++)
        {
            int target_x = gpu_coords[gpu_idx][0];
            int target_y = gpu_coords[gpu_idx][1];

            int *temp_buffer = (int *)malloc(sizeof(int));
            InterChiplet::receiveMessage(idX, idY, target_x, target_y,
                                         temp_buffer, sizeof(int));
            gpu_frontier_sizes[gpu_idx] = *temp_buffer;
            global_frontier_size += *temp_buffer;
            free(temp_buffer);
        }

        std::cout << "CPU: 第 " << current_level << " 轮，全局前沿大小: " << global_frontier_size << std::endl;

        // 将全局前沿大小广播给所有GPU
        for (int gpu_idx = first; gpu_idx < last; gpu_idx++)
        {
            int target_x = gpu_coords[gpu_idx][0];
            int target_y = gpu_coords[gpu_idx][1];

            InterChiplet::sendMessage(target_x, target_y, idX, idY,
                                      &global_frontier_size, sizeof(int));
        }

        // 如果全局前沿为空，退出循环
        if (global_frontier_size == 0)
        {
            break;
        }

        current_level++;
    }

    std::cout << "CPU: BFS全局同步完成，共迭代 " << current_level - 1 << " 轮" << std::endl;

    // 接收所有GPU的BFS结果
    std::cout << "\nCPU: 开始接收GPU的BFS结果..." << std::endl;
    std::vector<int> final_distances(TOTAL_VERTICES,-1);

    for (int gpu_idx = first; gpu_idx < last; gpu_idx++)
    {
        int target_x = gpu_coords[gpu_idx][0];
        int target_y = gpu_coords[gpu_idx][1];
        int start_idx = LOCAL_TO_GLOBAL(gpu_idx, 0);

        std::cout << "CPU: 等待接收GPU " << gpu_idx << " (" << target_x << "," << target_y << ") 的结果" << std::endl;

        int *temp_buffer = (int *)malloc(VERTICES_PER_GPU * sizeof(int));
        InterChiplet::receiveMessage(idX, idY, target_x, target_y,
                                     temp_buffer,
                                     VERTICES_PER_GPU * sizeof(int));

        memcpy(final_distances.data() + start_idx, temp_buffer,
               VERTICES_PER_GPU * sizeof(int));
        free(temp_buffer);

        std::cout << "CPU: 已接收GPU " << gpu_idx << " 的结果" << std::endl;
    }
    std::cout << "CPU: 已接收所有GPU的BFS结果" << std::endl;

    // 验证并打印结果
    std::cout << "\nCPU: BFS结果验证（前30个顶点）：" << std::endl;
    int reachable_count = 0;
    int max_distance = 0;

    for (int i = 0; i < 30; i++)
    {
        std::cout << "顶点 " << i << ": 距离 = " << final_distances[i] << std::endl;

    }

    // 统计全局结果
    for (int i = 0; i < TOTAL_VERTICES; i++)
    {
        if (final_distances[i] != -1)
        {
            reachable_count++;
            if (final_distances[i] > max_distance)
            {
                max_distance = final_distances[i];
            }
        }
    }

    std::cout << "\nCPU: BFS全局统计结果：" << std::endl;
    std::cout << "CPU: 源顶点: " << source << std::endl;
    std::cout << "CPU: 总可达顶点数: " << reachable_count << "/" << TOTAL_VERTICES << std::endl;
    std::cout << "CPU: 最大距离: " << max_distance << std::endl;
    std::cout << "CPU: 不可达顶点数: " << TOTAL_VERTICES - reachable_count << std::endl;

    std::cout << "\nCPU: BFS基准测试完成！" << std::endl;

    ae_dump("OUTPUT",final_distances.data(),final_distances.size()*sizeof(int));
    ae_info("BFS",TOTAL_VERTICES,source);
    return 0;
}

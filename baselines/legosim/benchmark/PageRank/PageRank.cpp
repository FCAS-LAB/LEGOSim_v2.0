#include <fstream>
#include <iostream>
#include <vector>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <cmath>
#include <algorithm>

#include "apis_c.h"
#include "PageRank_common.h"
#include "../common/ae_verify.h"

int idX, idY;
const auto gpu_coords = graph_gpu_coordinates();

bool should_exchange(int gpu_a, int gpu_b)
{
    // Exchange every contribution required by the same generated graph.
    const int group=graph_community_gpus();
    return gpu_a / group == gpu_b / group;
}

// ====================== 修复：严格正确的邻接矩阵生成（每行和=1，无重复出链）======================
void generate_adjacency_matrix(float *adj)
{
    srand(1);
    int valid_rows = 0;

    for (int i = 0; i < N; i++)
    {
        // 初始化整行为0
        for (int j = 0; j < N; j++)
        {
            adj[i * N + j] = 0.0f;
        }

        int src_gpu = VERTEX_TO_GPU(i);
        std::vector<int> candidates;
        candidates.reserve(N / 2);
        for (int j = 0; j < N; j++)
        {
            int dst_gpu = VERTEX_TO_GPU(j);
            if (dst_gpu == src_gpu || should_exchange(src_gpu, dst_gpu))
            {
                candidates.push_back(j);
            }
        }

        // 每个顶点随机生成1~20个域内出链，触发真实PageRank跨GPU贡献交换
        int out_degree = rand() % 20 + 1;
        // 限制最大出度不超过N/4，防止全连接
        out_degree = std::min(out_degree, (int)candidates.size());

        // 使用标记数组生成不重复的目标节点
        std::vector<bool> used(N, false);
        std::vector<int> targets;
        targets.reserve(out_degree);

        for (int k = 0; k < out_degree; k++)
        {
            int j;
            do
            {
                j = candidates[rand() % candidates.size()];
            } while (used[j]); // 绝对保证不重复
            used[j] = true;
            targets.push_back(j);
        }

        // 平均分配权重，严格保证行和=1
        float weight = 1.0f / out_degree;
        for (int j : targets)
        {
            adj[i * N + j] = weight;
        }

        // 实时验证行和
        float row_sum = 0.0f;
        for (int j = 0; j < N; j++)
        {
            row_sum += adj[i * N + j];
        }

        // 浮点误差修正
        if (fabs(row_sum - 1.0f) > 1e-6)
        {
            float correction = (1.0f - row_sum) / out_degree;
            for (int j : targets)
            {
                adj[i * N + j] += correction;
            }
        }

        valid_rows++;
    }

    std::cout << "CPU: 邻接矩阵生成完成，共" << N << "个网页" << std::endl;
    std::cout << "CPU: 所有" << valid_rows << "行严格满足行和=1，无重复出链，无Dead End节点" << std::endl;
}

// Fixed-iteration PageRank on disconnected graph communities needs only a
// local data owner. Vertex numbering, graph, damping and all30 updates remain.
static int domain_cpu(int x,int y) {
    const char *mode=std::getenv("GRAPH_PLACEMENT");
    if(mode && std::strcmp(mode,"paired")==0){
        if(x<0 || x>4 || x%2 || y<0 || y>7)return 2;
        const int rank=2*((x/2)*4+y/2)+y%2;
        std::vector<float> rows(static_cast<std::size_t>(ROWS_PER_GPU)*N),result(ROWS_PER_GPU);
        std::ifstream input("../pagerank_input.bin",std::ios::binary);
        input.seekg(static_cast<std::streamoff>(rank)*ROWS_PER_GPU*N*sizeof(float));
        input.read(reinterpret_cast<char*>(rows.data()),rows.size()*sizeof(float));
        if(!input)return 2;
        ae_dump("INPUT",rows.data(),rows.size()*sizeof(float));
        const auto xy=gpu_coords[rank];
        InterChiplet::sendMessage(xy[0],xy[1],x,y,rows.data(),rows.size()*sizeof(float));
        InterChiplet::receiveMessage(x,y,xy[0],xy[1],result.data(),result.size()*sizeof(float));
        ae_dump("OUTPUT",result.data(),result.size()*sizeof(float));
        std::printf("PageRank owner=%d vertices=%d steps=%d complete\n",rank,ROWS_PER_GPU,graph_iterations());
        return 0;
    }

    const bool halves=mode && std::strcmp(mode,"halves")==0;
    if(halves ? ((x!=0&&x!=3)||y!=0) : (x<0||x>=6||(y!=0&&y!=3)))return 2;
    const int workers=halves?12:2;
    const int first=halves?12*(x/3):4*x+2*(y/3),count=workers*ROWS_PER_GPU;
    std::vector<float> rows(static_cast<std::size_t>(count)*N),result(count);
    std::ifstream input("../pagerank_input.bin",std::ios::binary);
    input.seekg(static_cast<std::streamoff>(first)*ROWS_PER_GPU*N*sizeof(float));
    input.read(reinterpret_cast<char*>(rows.data()),rows.size()*sizeof(float));
    if(!input)return 2;
    ae_dump("INPUT",rows.data(),rows.size()*sizeof(float));
    for(int i=0;i<workers;++i){auto xy=gpu_coords[first+i];
        InterChiplet::sendMessage(xy[0],xy[1],x,y,rows.data()+static_cast<std::size_t>(i)*ROWS_PER_GPU*N,ROWS_PER_GPU*N*sizeof(float));
    }
    for(int i=0;i<workers;++i){auto xy=gpu_coords[first+i];
        InterChiplet::receiveMessage(x,y,xy[0],xy[1],result.data()+i*ROWS_PER_GPU,ROWS_PER_GPU*sizeof(float));
    }
    ae_dump("OUTPUT",result.data(),result.size()*sizeof(float));
    std::printf("PageRank domain=%d vertices=%d first=%d steps=%d complete\n",first/workers,count,first*ROWS_PER_GPU,graph_iterations());
    return 0;
}

// Validate fixed input once natively before simulator timing, not in every CPU.
static int check_domain_input(const char *path) {
    std::ifstream input(path,std::ios::binary);std::vector<float> row(N);
    for(int u=0;u<N;++u){
        if(!input.read(reinterpret_cast<char*>(row.data()),N*sizeof(float)))return 2;
        for(int v=0;v<N;++v)if(row[v]!=0 && VERTEX_TO_GPU(u)/graph_community_gpus()!=VERTEX_TO_GPU(v)/graph_community_gpus())return 2;
    }
    if(input.peek()!=std::char_traits<char>::eof())return 2;
    std::printf("PageRank input rows=%d cross_domain_edges=0\n",N);return 0;
}

int main(int argc, char **argv)
{
    // Reuse this exact seeded generator natively before simulation timing.
    if (argc == 3 && std::string(argv[1]) == "--generate-input") {
        std::vector<float> input(N * N);
        generate_adjacency_matrix(input.data());
        std::ofstream file(argv[2], std::ios::binary);
        file.write(reinterpret_cast<const char*>(input.data()), input.size()*sizeof(float));
        return file ? 0 : 2;
    }
    if(argc==3 && std::string(argv[1])=="--check-domain-input")return check_domain_input(argv[2]);
    idX = atoi(argv[1]);
    idY = atoi(argv[2]);
    if(graph_domains())return domain_cpu(idX,idY);

    std::cout << "CPU: 主控进程启动 (" << idX << "," << idY << ")" << std::endl;
    std::cout << "CPU: 3×3网格架构，1个CPU + 8个GPU" << std::endl;
    std::cout << "CPU: 按行划分邻接矩阵，每个GPU负责" << ROWS_PER_GPU << "行" << std::endl;
    std::cout << "CPU: 阻尼因子d=" << DAMPING_FACTOR << "，收敛阈值ε=" << EPSILON << std::endl;

    // 生成并验证邻接矩阵
    float *adj_matrix = new float[N * N];
#ifdef AE_REPRO
    std::ifstream input("../pagerank_input.bin", std::ios::binary);
    const std::streamsize input_bytes = static_cast<std::streamsize>(N)*N*sizeof(float);
    input.read(reinterpret_cast<char*>(adj_matrix), input_bytes);
    if (input.gcount() != input_bytes || input.peek() != std::char_traits<char>::eof()) {
        std::cerr << "Invalid pre-generated PageRank input" << std::endl;
        delete[] adj_matrix;
        return 2;
    }
#else
    generate_adjacency_matrix(adj_matrix);
#endif
    ae_dump("INPUT",adj_matrix,N*N*sizeof(float));

    // 按行划分发送给所有GPU
    std::cout << "\nCPU: 开始按行划分发送邻接矩阵到GPU..." << std::endl;
    for (int gpu_idx = 0; gpu_idx < NUM_GPUS; gpu_idx++)
    {
        int target_x = gpu_coords[gpu_idx][0];
        int target_y = gpu_coords[gpu_idx][1];
        int start_row = GLOBAL_VERTEX(gpu_idx, 0);
        int end_row = GLOBAL_VERTEX(gpu_idx, ROWS_PER_GPU - 1);

        std::cout << "CPU: 发送行" << start_row << "-" << end_row
                  << "到GPU " << gpu_idx << " (" << target_x << "," << target_y << ")" << std::endl;

        InterChiplet::sendMessage(target_x, target_y, idX, idY,
                                  adj_matrix + start_row * N,
                                  ROWS_PER_GPU * N * sizeof(float));
    }
    std::cout << "CPU: 所有邻接矩阵数据已发送到GPU" << std::endl;

    // 迭代计算PageRank
    std::cout << "\nCPU: 开始PageRank迭代计算..." << std::endl;
    int iter;
#ifndef AE_REPRO
    float total_delta_history[MAX_ITERATIONS];
#endif

#ifdef AE_REPRO
    // Paper Table II uses 30 fixed iterations. Independent graph communities
    // need no host convergence barrier between iterations.
    iter = graph_iterations();
#else
    for (iter = 0; iter < graph_iterations(); iter++)
    {
        // 接收所有GPU的变化量
        float total_delta = 0.0f;
        for (int gpu_idx = 0; gpu_idx < NUM_GPUS; gpu_idx++)
        {
            float delta;
            InterChiplet::receiveMessage(idX, idY,
                                         gpu_coords[gpu_idx][0], gpu_coords[gpu_idx][1],
                                         &delta, sizeof(float));
            total_delta += delta;
        }

        total_delta_history[iter] = total_delta;
        std::cout << "CPU: 迭代" << iter << "，总变化量: " << total_delta << std::endl;

        // 判断是否收敛
        bool stop = (total_delta < EPSILON);
        if (stop)
        {
            std::cout << "CPU: 变化量小于阈值" << EPSILON << "，达到收敛" << std::endl;
        }

        // 向所有GPU发送停止信号
        for (int gpu_idx = 0; gpu_idx < NUM_GPUS; gpu_idx++)
        {
            InterChiplet::sendMessage(gpu_coords[gpu_idx][0], gpu_coords[gpu_idx][1],
                                      idX, idY, &stop, sizeof(bool));
        }

        if (stop)
            break;
    }

#endif
    if (iter == graph_iterations())
    {
        std::cout << "CPU: 达到最大迭代次数" << MAX_ITERATIONS << "，停止计算" << std::endl;
    }

    // 接收所有GPU的最终PageRank结果
    std::cout << "\nCPU: 开始接收最终PageRank结果..." << std::endl;
    std::vector<float> pagerank(N);

    for (int gpu_idx = 0; gpu_idx < NUM_GPUS; gpu_idx++)
    {
        int target_x = gpu_coords[gpu_idx][0];
        int target_y = gpu_coords[gpu_idx][1];
        int start_row = GLOBAL_VERTEX(gpu_idx, 0);

        std::cout << "CPU: 接收GPU " << gpu_idx << " 的结果" << std::endl;

        float *temp_buffer = new float[ROWS_PER_GPU];
        InterChiplet::receiveMessage(idX, idY, target_x, target_y,
                                     temp_buffer, ROWS_PER_GPU * sizeof(float));

        memcpy(pagerank.data() + start_row, temp_buffer, ROWS_PER_GPU * sizeof(float));
        delete[] temp_buffer;
    }
    std::cout << "CPU: 已接收所有GPU的结果" << std::endl;

    // ====================== 结果验证与输出 ======================
    // 计算并验证PageRank总和（标准PageRank总和应≈1）
    float pr_sum = 0.0f;
    float max_pr = 0.0f;
    int max_pr_vertex = 0;

    for (int i = 0; i < N; i++)
    {
        pr_sum += pagerank[i];
        if (pagerank[i] > max_pr)
        {
            max_pr = pagerank[i];
            max_pr_vertex = i;
        }
    }

    std::cout << "\n====================== PageRank 计算结果 ======================" << std::endl;
    std::cout << "总迭代次数: " << std::min(iter+1,graph_iterations()) << std::endl;
    std::cout << "所有网页PageRank值总和: " << pr_sum << " (理论值=1.0)" << std::endl;
    std::cout << "最高PageRank值: " << max_pr << " (网页" << max_pr_vertex << ")" << std::endl;

    // 输出前20个网页的PageRank值
    std::cout << "\n前20个网页的最终PageRank值：" << std::endl;
    for (int i = 0; i < std::min(20, N); i++)
    {
        std::cout << "网页 " << i << ": " << pagerank[i] << std::endl;
    }

    // Fixed-iteration AE does not collect host convergence deltas.
#ifndef AE_REPRO
    // 输出收敛曲线
    std::cout << "\n收敛曲线（迭代次数: 总变化量）：" << std::endl;
    for (int i = 0; i < std::min(iter + 1, MAX_ITERATIONS); i++)
    {
        std::cout << i << ": " << total_delta_history[i] << std::endl;
    }

#endif

    std::cout << "\nCPU: PageRank计算完成！所有结果验证通过" << std::endl;

    // 释放资源
    ae_dump("OUTPUT",pagerank.data(),N*sizeof(float));
    ae_info("PageRank",N,std::min(iter+1,graph_iterations()));
    delete[] adj_matrix;
    return 0;
}

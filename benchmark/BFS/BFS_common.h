#ifndef COMMON_H
#define COMMON_H

// 图的总顶点数（必须能被GPU数量整除）
#ifdef AE_REPRO
#define TOTAL_VERTICES (AE_GPUS * 256 * AE_LOAD)
#elif defined(AE_SMOKE)
#define TOTAL_VERTICES 96
#else
#define TOTAL_VERTICES 3000
#endif
// GPU数量
#ifdef AE_REPRO
#define NUM_GPUS AE_GPUS
#else
#define NUM_GPUS 6
#endif
// 每个GPU负责的顶点数
#define VERTICES_PER_GPU (TOTAL_VERTICES / NUM_GPUS)
// BFS源顶点（全局编号）
#define SOURCE_VERTEX 0
// 最大边数（每个顶点最多10条边）
#ifdef AE_SMOKE
#define MAX_EDGES_PER_VERTEX 4
#else
#define MAX_EDGES_PER_VERTEX 10
#endif
// 最大远程前沿大小
#ifdef AE_REPRO
#define MAX_REMOTE_FRONTIER (VERTICES_PER_GPU * MAX_EDGES_PER_VERTEX)
#else
#define MAX_REMOTE_FRONTIER 1000
#endif

// GPU坐标列表（与YAML配置完全对应）
#ifdef AE_REPRO
#define GPU_COORDS AE_GPU_COORDS
#else
#define GPU_COORDS {{0, 1}, {1, 0}, {1, 1}, {0, 2}, {1, 2}, {2, 0}}
#endif

// 顶点ID转换宏
#define GLOBAL_TO_GPU_INDEX(gid) ((gid) / VERTICES_PER_GPU)
#define GLOBAL_TO_LOCAL(gid) ((gid) % VERTICES_PER_GPU)
#define LOCAL_TO_GLOBAL(gpu_idx, lid) ((gpu_idx) * VERTICES_PER_GPU + (lid))

#include <array>
#include <cstdlib>
#include <cstring>
inline bool bfs_domains() {const char *mode=std::getenv("BFS_LAYOUT");return mode&&std::strcmp(mode,"domains")==0;}
inline std::array<std::array<int,2>,NUM_GPUS> bfs_gpu_coordinates() {
    const int original[NUM_GPUS][2]=GPU_COORDS;std::array<std::array<int,2>,NUM_GPUS> result;
    for(int i=0;i<NUM_GPUS;++i)result[i]={{original[i][0],original[i][1]}};
    if(bfs_domains())for(int i=0;i<NUM_GPUS;++i){const int dx[6]={0,0,0,1,1,1},dy[6]={1,2,3,0,1,2},d=i/6;result[i]={{2*(d/2)+dx[i%6],4*(d%2)+dy[i%6]}};}
    return result;
}
inline std::array<int,2> bfs_cpu_coordinates(int rank) {const int d=rank/6;return bfs_domains()?std::array<int,2>{{2*(d/2),4*(d%2)}}:std::array<int,2>{{0,0}};}
#endif // COMMON_H

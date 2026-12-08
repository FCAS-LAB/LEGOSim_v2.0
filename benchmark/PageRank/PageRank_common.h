#ifndef COMMON_H
#define COMMON_H

#include <cmath>

// 条件编译：区分CUDA和C++环境
#ifdef __CUDACC__
#define HOST_DEVICE __host__ __device__
#else
#define HOST_DEVICE
#endif

// PageRank配置参数
#ifdef AE_REPRO
#define N (AE_GPUS * 64 * AE_LOAD)
#elif defined(AE_SMOKE)
#define N 32
#else
#define N 768                 // 网页总数（必须能被NUM_GPUS整除），控制单轮运行时间在分钟级
#endif
#ifdef AE_REPRO
#define NUM_GPUS AE_GPUS
#else
#define NUM_GPUS 8
#endif //            // 8个GPU计算单元
#define ROWS_PER_GPU (N / NUM_GPUS)  // 每个GPU负责的行数
#define DAMPING_FACTOR 0.85f  // 阻尼因子
#define EPSILON 1e-6f         // 收敛阈值
#ifdef AE_REPRO
#define MAX_ITERATIONS 30
#elif defined(AE_SMOKE)
#define MAX_ITERATIONS 2
#else
#define MAX_ITERATIONS 50     // 最大迭代次数
#endif

// 3×3网格GPU坐标列表（CPU在(0,0)）
#ifdef AE_REPRO
#define GPU_COORDS AE_GPU_COORDS
#else
#define GPU_COORDS { \
    {0,1}, {0,2}, \
    {1,0}, {1,1}, {1,2}, \
    {2,0}, {2,1}, {2,2}  \
}

#endif

// 顶点到GPU的映射（按行划分）
#define VERTEX_TO_GPU(v) ((v) / ROWS_PER_GPU)
#define LOCAL_VERTEX(v) ((v) % ROWS_PER_GPU)
#define GLOBAL_VERTEX(gpu, local) ((gpu) * ROWS_PER_GPU + (local))


#include <cstdio>
#include <cstdlib>
// The identical generator and receiver schedule use this input community size.
// This changes graph structure, never the PageRank update or iteration count.
inline int graph_community_gpus() {
    static const int group=[]() {
        const char *value=std::getenv("GRAPH_COMMUNITY_GPUS");
        if (!value) return 2;
        char *end=nullptr;long size=std::strtol(value,&end,10);
        if (!*value || *end || size<2 || size>NUM_GPUS || NUM_GPUS%size) {
            std::fprintf(stderr,"GRAPH_COMMUNITY_GPUS must divide NUM_GPUS and be 2..NUM_GPUS\n");
            std::exit(2);
        }
        return static_cast<int>(size);
    }();
    return group;
}

#include <array>
#include <cstring>
inline std::array<std::array<int,2>,NUM_GPUS> graph_gpu_coordinates() {
    const int original[NUM_GPUS][2] = GPU_COORDS;
    std::array<std::array<int,2>,NUM_GPUS> result;
    for (int i=0;i<NUM_GPUS;++i) result[i]={{original[i][0],original[i][1]}};
    const char *mode=std::getenv("GRAPH_PLACEMENT");
    if (!mode || std::strcmp(mode,"row")==0) return result;
    if (std::strcmp(mode,"halves")==0) {
        if(NUM_GPUS!=24 || graph_community_gpus()!=12){std::fprintf(stderr,"halves requires24GPUs and12GPUcommunities\n");std::exit(2);}
        const int local[12][2]={{0,1},{0,2},{0,3},{0,4},{0,5},{1,0},{1,1},{1,2},{1,3},{1,4},{1,5},{2,0}};
        for(int i=0;i<NUM_GPUS;++i)result[i]={{3*(i/12)+local[i%12][0],local[i%12][1]}};
        return result;
    }
    if (std::strcmp(mode,"paired")==0) {
        if(NUM_GPUS!=24 || graph_community_gpus()!=2){std::fprintf(stderr,"paired requires24GPUs and2GPUcommunities\n");std::exit(2);}
        for(int i=0;i<NUM_GPUS;++i){const int d=i/2;result[i]={{2*(d/4)+1,2*(d%4)+i%2}};}
        return result;
    }
    if (std::strcmp(mode,"domains")==0) {
        if (NUM_GPUS!=24 || graph_community_gpus()!=2) {std::fprintf(stderr,"domains requires24GPUs and2GPUcommunities\n");std::exit(2);}
        for(int i=0;i<NUM_GPUS;++i)result[i]={{i/4,3*((i/2)%2)+1+i%2}};
        return result;
    }
    if (std::strcmp(mode,"snake")) {
        std::fprintf(stderr,"GRAPH_PLACEMENT must be row, snake or domains\n");std::exit(2);
    }
    int width=1;while(width*width<NUM_GPUS+1) ++width;
    int index=0;
    for(int x=0;x<width && index<NUM_GPUS;++x) for(int step=0;step<width;++step) {
        const int y=x%2 ? width-1-step : step;
        if(x==0 && y==0) continue;
        if(index<NUM_GPUS) result[index++]={{x,y}};
    }
    return result;
}
inline bool graph_domains() {
    const char *mode=std::getenv("GRAPH_PLACEMENT");
    return mode && (std::strcmp(mode,"domains")==0 || std::strcmp(mode,"paired")==0 || std::strcmp(mode,"halves")==0);
}
inline std::array<int,2> graph_cpu_coordinates(int rank) {
    const char *mode=std::getenv("GRAPH_PLACEMENT");
    if(mode && std::strcmp(mode,"halves")==0)return {{3*(rank/12),0}};
    if(mode && std::strcmp(mode,"paired")==0){const int d=rank/2;return {{2*(d/4),2*(d%4)+rank%2}};}
    return graph_domains()?std::array<int,2>{{rank/4,3*((rank/2)%2)}}:std::array<int,2>{{0,0}};
}
inline int graph_iterations() {
    const char *value=std::getenv("GRAPH_ITERATIONS");if(!value)return MAX_ITERATIONS;
    char *end=nullptr;long steps=std::strtol(value,&end,10);
    if(!*value||*end||steps<1||steps>MAX_ITERATIONS){std::fprintf(stderr,"Invalid PageRank iteration count\n");std::exit(2);}
    return static_cast<int>(steps);
}
#endif // COMMON_H

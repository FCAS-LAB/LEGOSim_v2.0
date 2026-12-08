#ifndef COMMON_H
#define COMMON_H

#include <cmath>

#ifdef __CUDACC__
#define HOST_DEVICE __host__ __device__
#else
#define HOST_DEVICE
#endif

// 泊松方程求解参数
#ifdef AE_REPRO
#define SUBREGION_N (32 * AE_LOAD)
#elif defined(AE_SMOKE)
#define SUBREGION_N 4
#else
#define SUBREGION_N 192            // 每个GPU负责的子区域大小
#endif
#ifdef AE_REPRO
#define PDE_DIM AE_PDE_DIM
#define CPU_X 5
#define CPU_Y 5
#else
#define PDE_DIM 3
#define CPU_X 0
#define CPU_Y 0
#endif
#define NODE_COUNT (PDE_DIM * PDE_DIM)
#define GLOBAL_N (PDE_DIM * SUBREGION_N) // 全局网格大小 576×576
#define H (1.0f / (GLOBAL_N - 1))  // 网格步长
#ifdef AE_REPRO
#define MAX_ITERATIONS 64
#elif defined(AE_SMOKE)
#define MAX_ITERATIONS 2
#else
#define MAX_ITERATIONS 1000        // 最大迭代次数
#endif
#define EPSILON 1e-6f              // 收敛阈值（残差最大值）

// 3×3节点拓扑（(0,0)为纯CPU主控，不参与计算）
#define ALL_NODES { \
    {0, 0}, {0, 1}, {0, 2}, {1, 0}, {1, 1}, {1, 2}, {2, 0}, {2, 1}, {2, 2}}

#endif // COMMON_H

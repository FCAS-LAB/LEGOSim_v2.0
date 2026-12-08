#include <stdio.h>
#include <cstring>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "apis_cu.h"
#include "cuda_runtime.h"
#include "device_launch_parameters.h"
#include "PDE_common.h"
#include "../common/host_messages.cuh"

#define CUDA_CHECK(err)                                                                              \
    if (err != cudaSuccess)                                                                          \
    {                                                                                                \
        printf("GPU (%d,%d) CUDA错误: %s，行号: %d\n", idX, idY, cudaGetErrorString(err), __LINE__); \
        exit(1);                                                                                     \
    }

// 雅可比迭代内核：计算u_new和残差
__global__ void jacobi_iteration_kernel(
    const float *__restrict__ d_u_old,
    float *__restrict__ d_u_new,
    const float *__restrict__ d_f,
    float *__restrict__ d_residual,
    int node_x, int node_y)
{
    int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= SUBREGION_N * SUBREGION_N)
        return;

    int i = idx / SUBREGION_N + 1;
    int j = idx % SUBREGION_N + 1;

    // 计算全局坐标
    int global_i = node_x * SUBREGION_N + (i - 1);
    int global_j = node_y * SUBREGION_N + (j - 1);

    // 全局物理边界点保持为0，不参与更新
    if (global_i == 0 || global_i == GLOBAL_N - 1 ||
        global_j == 0 || global_j == GLOBAL_N - 1)
    {
        d_u_new[i * (SUBREGION_N + 2) + j] = 0.0f;
        d_residual[idx] = 0.0f;
        return;
    }

    float old_val = d_u_old[i * (SUBREGION_N + 2) + j];
    float f_val = d_f[(i - 1) * SUBREGION_N + (j - 1)];

    // 五点有限差分格式
    float new_val = (d_u_old[(i - 1) * (SUBREGION_N + 2) + j] +
                     d_u_old[(i + 1) * (SUBREGION_N + 2) + j] +
                     d_u_old[i * (SUBREGION_N + 2) + (j - 1)] +
                     d_u_old[i * (SUBREGION_N + 2) + (j + 1)] -
                     H * H * f_val) /
                    4.0f;

    d_u_new[i * (SUBREGION_N + 2) + j] = new_val;
    d_residual[idx] = fabsf(new_val - old_val);
}

// Two colors cover all edges of each mesh axis. Each phase has disjoint
// neighbor pairs; every pair exchanges the same old-iteration boundary values.
static void exchange_colored_halos(int x,int y,float *u) {
    for (int axis=0;axis<2;++axis) for (int color=0;color<2;++color) {
        int pos=axis==0?x:y;
        bool lower=pos%2==color;
        int neighbor=pos+(lower?1:-1);
        if (neighbor<0 || neighbor>=PDE_DIM) continue;
        int nx=axis==0?neighbor:x,ny=axis==1?neighbor:y;
        float outgoing[SUBREGION_N],incoming[SUBREGION_N];
        for (int k=0;k<SUBREGION_N;++k) {
            int i=axis==0?(lower?SUBREGION_N:1):k+1;
            int j=axis==1?(lower?SUBREGION_N:1):k+1;
            outgoing[k]=u[i*(SUBREGION_N+2)+j];
        }
        if (nx==CPU_X && ny==CPU_Y) {
            std::memset(incoming,0,sizeof(incoming));
        } else if (lower) {
            sendHostMessage(nx,ny,x,y,outgoing,sizeof(outgoing));
            receiveHostMessage(x,y,nx,ny,incoming,sizeof(incoming));
        } else {
            receiveHostMessage(x,y,nx,ny,incoming,sizeof(incoming));
            sendHostMessage(nx,ny,x,y,outgoing,sizeof(outgoing));
        }
        for (int k=0;k<SUBREGION_N;++k) {
            int i=axis==0?(lower?SUBREGION_N+1:0):k+1;
            int j=axis==1?(lower?SUBREGION_N+1:0):k+1;
            u[i*(SUBREGION_N+2)+j]=incoming[k];
        }
    }
}

int main(int argc, char **argv)
{
    int idX = atoi(argv[1]);
    int idY = atoi(argv[2]);
    const char *halo_mode=std::getenv("PDE_HALO_ORDER");
    const char *buffer_mode=std::getenv("PDE_BUFFER_MODE");
    bool colored=halo_mode && std::strcmp(halo_mode,"colored")==0;
    bool swap_buffers=buffer_mode && std::strcmp(buffer_mode,"swap")==0;
    if ((halo_mode && !colored && std::strcmp(halo_mode,"legacy")) ||
        (buffer_mode && !swap_buffers && std::strcmp(buffer_mode,"legacy"))) return 2;
    printf("PDE halo=%s buffers=%s\n",colored?"colored":"legacy",swap_buffers?"swap":"legacy");


    printf("GPU (%d,%d): 计算节点启动\n", idX, idY);

    // 分配GPU内存
    float *d_u_old, *d_u_new, *d_f, *d_residual;
    CUDA_CHECK(cudaMalloc(&d_u_old, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float)));
    CUDA_CHECK(cudaMalloc(&d_u_new, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float)));
    CUDA_CHECK(cudaMalloc(&d_f, SUBREGION_N * SUBREGION_N * sizeof(float)));
    CUDA_CHECK(cudaMalloc(&d_residual, SUBREGION_N * SUBREGION_N * sizeof(float)));

    float *d_result=d_u_new;

    // 接收初始化数据（u带边界 + f内部点）
    float h_data[(SUBREGION_N + 2) * (SUBREGION_N + 2) + SUBREGION_N * SUBREGION_N];
    float *h_u_old = h_data;
    float *h_f = h_data + (SUBREGION_N + 2) * (SUBREGION_N + 2);
    receiveHostMessage(idX, idY, CPU_X, CPU_Y, h_data, sizeof(h_data));

    // 拷贝数据到GPU
    CUDA_CHECK(cudaMemcpy(d_u_old, h_u_old, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d_u_new, h_u_old, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(d_f, h_f, SUBREGION_N * SUBREGION_N * sizeof(float), cudaMemcpyHostToDevice));

    printf("GPU (%d,%d): 初始化数据接收完成\n", idX, idY);

    // 内核配置
    const int threads_per_block = 256;
    const int blocks = (SUBREGION_N * SUBREGION_N + threads_per_block - 1) / threads_per_block;

    // 迭代求解
    for (int iter = 0; iter < MAX_ITERATIONS; iter++)
    {
        if (colored) exchange_colored_halos(idX,idY,h_u_old);
        else {
        float h_send[SUBREGION_N], h_recv[SUBREGION_N];

        // 边界交换：上邻居(idX-1, idY)
        if (idX > 0)
        {
            if (idX - 1 == CPU_X && idY == CPU_Y)
            {
                // 邻居是CPU主控，直接设为边界0
                for (int j = 0; j < SUBREGION_N; j++)
                    h_u_old[0 * (SUBREGION_N + 2) + (j + 1)] = 0.0f;
            }
            else
            {
                receiveHostMessage(idX, idY, idX - 1, idY, h_recv, sizeof(h_recv));
                for (int j = 0; j < SUBREGION_N; j++)
                    h_u_old[0 * (SUBREGION_N + 2) + (j + 1)] = h_recv[j];
                for (int j = 0; j < SUBREGION_N; j++)
                    h_send[j] = h_u_old[1 * (SUBREGION_N + 2) + (j + 1)];
                sendHostMessage(idX - 1, idY, idX, idY, h_send, sizeof(h_send));
            }
        }

        // 边界交换：下邻居(idX+1, idY)
        if (idX < PDE_DIM - 1)
        {
            for (int j = 0; j < SUBREGION_N; j++)
                h_send[j] = h_u_old[SUBREGION_N * (SUBREGION_N + 2) + (j + 1)];
            sendHostMessage(idX + 1, idY, idX, idY, h_send, sizeof(h_send));
            receiveHostMessage(idX, idY, idX + 1, idY, h_recv, sizeof(h_recv));
            for (int j = 0; j < SUBREGION_N; j++)
                h_u_old[(SUBREGION_N + 1) * (SUBREGION_N + 2) + (j + 1)] = h_recv[j];
        }

        // 边界交换：左邻居(idX, idY-1)
        if (idY > 0)
        {
            if (idX == CPU_X && idY - 1 == CPU_Y)
            {
                // 邻居是CPU主控，直接设为边界0
                for (int i = 0; i < SUBREGION_N; i++)
                    h_u_old[(i + 1) * (SUBREGION_N + 2) + 0] = 0.0f;
            }
            else
            {
                receiveHostMessage(idX, idY, idX, idY - 1, h_recv, sizeof(h_recv));
                for (int i = 0; i < SUBREGION_N; i++)
                    h_u_old[(i + 1) * (SUBREGION_N + 2) + 0] = h_recv[i];
                for (int i = 0; i < SUBREGION_N; i++)
                    h_send[i] = h_u_old[(i + 1) * (SUBREGION_N + 2) + 1];
                sendHostMessage(idX, idY - 1, idX, idY, h_send, sizeof(h_send));
            }
        }

        // 边界交换：右邻居(idX, idY+1)
        if (idY < PDE_DIM - 1)
        {
            for (int i = 0; i < SUBREGION_N; i++)
                h_send[i] = h_u_old[(i + 1) * (SUBREGION_N + 2) + SUBREGION_N];
            sendHostMessage(idX, idY + 1, idX, idY, h_send, sizeof(h_send));
            receiveHostMessage(idX, idY, idX, idY + 1, h_recv, sizeof(h_recv));
            for (int i = 0; i < SUBREGION_N; i++)
                h_u_old[(i + 1) * (SUBREGION_N + 2) + (SUBREGION_N + 1)] = h_recv[i];
        }

        }

        // 同步边界数据到GPU
        CUDA_CHECK(cudaMemcpy(d_u_old, h_u_old, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float), cudaMemcpyHostToDevice));

        // 执行雅可比迭代（传入节点坐标用于边界判断）
        jacobi_iteration_kernel<<<blocks, threads_per_block>>>(
            d_u_old, d_u_new, d_f, d_residual, idX, idY);
        CUDA_CHECK(cudaDeviceSynchronize());
        CUDA_CHECK(cudaGetLastError());

        d_result=d_u_new;

        // 计算本地最大残差
        float max_residual=0.0f;
#ifdef AE_REPRO
        if (!swap_buffers)
#endif
        {
        float h_residual[SUBREGION_N * SUBREGION_N];
        CUDA_CHECK(cudaMemcpy(h_residual, d_residual, sizeof(h_residual), cudaMemcpyDeviceToHost));


        for (int i = 0; i < SUBREGION_N * SUBREGION_N; i++)
        {
            if (h_residual[i] > max_residual)
                max_residual = h_residual[i];
        }

        }

#ifndef AE_REPRO
        // Adaptive legacy mode collects a global residual and stop flag.
        // Fixed64-step AE needs only the existing per-neighbor halo exchanges.
        // 发送残差给CPU
        sendHostMessage(CPU_X, CPU_Y, idX, idY, &max_residual, sizeof(float));

        // 接收停止信号
        bool stop;
        receiveHostMessage(idX, idY, CPU_X, CPU_Y, &stop, sizeof(bool));
        if (stop)
        {
            printf("GPU (%d,%d): 收到收敛信号，结束迭代\n", idX, idY);
            break;
        }

#endif
        // 交换新旧数组
        if (swap_buffers) std::swap(d_u_old,d_u_new);
        else CUDA_CHECK(cudaMemcpy(d_u_old, d_u_new, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float), cudaMemcpyDeviceToDevice));
        CUDA_CHECK(cudaMemcpy(h_u_old, d_u_old, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float), cudaMemcpyDeviceToHost));
    }

    // 发送最终结果给CPU
    float h_result[SUBREGION_N * SUBREGION_N];
    CUDA_CHECK(cudaMemcpy(h_u_old, d_result, (SUBREGION_N + 2) * (SUBREGION_N + 2) * sizeof(float), cudaMemcpyDeviceToHost));

    for (int i = 0; i < SUBREGION_N; i++)
    {
        for (int j = 0; j < SUBREGION_N; j++)
        {
            h_result[i * SUBREGION_N + j] = h_u_old[(i + 1) * (SUBREGION_N + 2) + (j + 1)];
        }
    }

    sendHostMessage(CPU_X, CPU_Y, idX, idY, h_result, sizeof(h_result));
    printf("GPU (%d,%d): 最终结果发送完成\n", idX, idY);

    // 释放资源
    CUDA_CHECK(cudaFree(d_u_old));
    CUDA_CHECK(cudaFree(d_u_new));
    CUDA_CHECK(cudaFree(d_f));
    CUDA_CHECK(cudaFree(d_residual));

    return 0;
}
#pragma once
#include "apis_cu.h"
#include <cstdio>
#include <cstdlib>
// The simulator's CUDA messaging API accepts device pointers. Stage host
// arrays explicitly; passing a host address silently reads GPU memory at it.
inline void hostMessageCheck(cudaError_t status) {
    if (status != cudaSuccess) { std::fprintf(stderr,"CUDA message staging: %s\n",cudaGetErrorString(status)); std::exit(2); }
}
inline void sendHostMessage(int dx,int dy,int sx,int sy,void *host,int bytes) {
    void *device=nullptr; hostMessageCheck(cudaMalloc(&device,bytes));
    hostMessageCheck(cudaMemcpy(device,host,bytes,cudaMemcpyHostToDevice));
    hostMessageCheck(sendMessage(dx,dy,sx,sy,device,bytes));
    hostMessageCheck(cudaFree(device));
}
inline void receiveHostMessage(int dx,int dy,int sx,int sy,void *host,int bytes) {
    void *device=nullptr; hostMessageCheck(cudaMalloc(&device,bytes));
    hostMessageCheck(receiveMessage(dx,dy,sx,sy,device,bytes));
    hostMessageCheck(cudaMemcpy(host,device,bytes,cudaMemcpyDeviceToHost));
    hostMessageCheck(cudaFree(device));
}

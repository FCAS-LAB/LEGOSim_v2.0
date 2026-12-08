#include <iostream>
#include <cstdint>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/time.h>
#include <cassert>
#include <cstdio>
#include <stdlib.h>
#include <unistd.h>
#include <fstream>
#include <iostream>
#include <string>
#include "apis_c.h"
#include "ResNet-50_schedule.h"
#include "../../interchiplet/includes/pipe_comm.h"
InterChiplet::PipeComm global_pipe_comm;

void resize(int64_t* src, int originalWidth, int originalHeight, int channels, int64_t* dest, int newWidth, int newHeight) {
    // 计算缩放比例
    double scaleX = static_cast<double>(originalWidth) / newWidth;
    double scaleY = static_cast<double>(originalHeight) / newHeight;

    // 遍历目标图像的每个像素
    for (int c = 0; c < channels; ++c) {
        for (int newY = 0; newY < newHeight; ++newY) {
            for (int newX = 0; newX < newWidth; ++newX) {
                // 计算在原始图像中的对应位置
                int srcX = static_cast<int>(newX * scaleX);
                int srcY = static_cast<int>(newY * scaleY);

                // 将原始图像对应位置的像素值赋给目标图像
                dest[(c * newHeight + newY) * newWidth + newX] = src[(c * originalHeight + srcY) * originalWidth + srcX];
            }
        }
    }
}

int main(int argc, char** argv) {
    int idX = atoi(argv[1]);
    int idY = atoi(argv[2]);
    int batch = atoi(argv[3]);
    
    // 匹配 CPU 发送的小规模维度: 4x4x1
    #ifdef AE_REPRO
    const int originalWidth = 32;
    const int originalHeight = 32;
#else
    const int originalWidth = 4;
    const int originalHeight = 4;
#endif
    const int channels = 1;
    const int packet=resnet_packet_images();
    int64_t* M = new int64_t[packet * originalWidth * originalHeight * channels];

    // 设置新的图像大小为 2x2，通道数不变
    #ifdef AE_REPRO
    const int newWidth = 16;
    const int newHeight = 16;
#else
    const int newWidth = 2;
    const int newHeight = 2;
#endif
    int64_t* resizedM = new int64_t[packet * newWidth * newHeight * channels];

    long long unsigned int timeNow = 1;
    long long int time_end;
    std::string fileName;

    // 因为有 Batch 循环，CiM 也需要持续处理
    // 假设您外部传入了 batch 数量，或者直接通过 while(true) 处理（这里以单次逻辑示范，您可以加 while 循环或根据 batch 修改）
#ifdef AE_REPRO
    const int lanes=resnet_domains()?1:AE_RESNET_LANES;
#else
    const int lanes=1;
#endif
    const int cpu_x=resnet_domains()?idX:5,cpu_y=5;
    if (batch%lanes) return 2;
    for(int start=0;start<batch/lanes;start+=packet) for(int lane=0;lane<lanes;++lane) {
        const int count=std::min(packet,batch/lanes-start);
        // 接收原始图像数据 (假设 CPU 在 5, 5)
        time_end = InterChiplet::readSync(timeNow, cpu_x, cpu_y, idX, idY, count * originalWidth * originalHeight * channels * sizeof(int64_t), 0).m_cycle_resp;
        fileName = InterChiplet::receiveSync(cpu_x, cpu_y, idX, idY);
        global_pipe_comm.read_data(fileName.c_str(), M, count * originalWidth * originalHeight * channels * sizeof(int64_t));
        
        // 调用缩放函数
        for(int j=0;j<count;++j)
            resize(M+j*originalWidth*originalHeight*channels, originalWidth, originalHeight, channels,
                   resizedM+j*newWidth*newHeight*channels, newWidth, newHeight);

        const int destination_x=resnet_direct()?(resnet_domains()?idX:lane):cpu_x;
        const int destination_y=resnet_direct()?1:cpu_y;
        // Forward exactly the same resized image to its consuming stage.
        time_end = InterChiplet::writeSync(time_end, idX, idY, destination_x, destination_y, count * newWidth * newHeight * channels * sizeof(int64_t), 0).m_cycle_resp;
        fileName = InterChiplet::sendSync(idX, idY, destination_x, destination_y);
        global_pipe_comm.write_data(fileName.c_str(), resizedM, count * newWidth * newHeight * channels * sizeof(int64_t));
        timeNow = time_end + 1; // Next batch starts after this response.
    }

    delete[] M;
    delete[] resizedM;
    return 0;
}
